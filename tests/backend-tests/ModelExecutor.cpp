/****************************************************************************
 Copyright (c) 2018-2019 Xiamen Yaji Software Co., Ltd.

 http://www.cocos2d-x.org

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
 ****************************************************************************/

#include "ModelExecutor.h"

#include "renderer/backend/NativeRenderContext.h"

#include <cstring>

using namespace cocos2d::backend;

ModelExecutor::Shared& ModelExecutor::shared()
{
    static Shared instance;
    return instance;
}

ModelExecutor::ModelExecutor(ExecutorReports& reports)
: RenderExecutor(reports)
, _random(shared().delaySeed)
{
    _caps.vendor = "model";
    _caps.maxTextureSize = 4096;
    _caps.maxVertexAttributes = 16;
    _caps.maxTextureUnits = 16;
}

namespace {

/** Replays a packet in recording order except for the one mistake that was asked for. */
struct FaultyReplay
{
    template <typename Command>
    void execute(const Command& command)
    {
        auto& shared = ModelExecutor::shared();
        const bool here = position++ == shared.faultPosition;
        constexpr bool isDraw = std::is_same_v<Command, DrawCommand>;
        constexpr bool isUpdate = std::is_same_v<Command, UpdateBufferCommand>;
        if (here && ((shared.fault == ModelExecutor::Fault::SKIP_COMMAND && isDraw) || (shared.fault == ModelExecutor::Fault::DROP_UPDATE && isUpdate)))
        {
            shared.faultHappened = true;
            return;
        }
        if (here && shared.fault != ModelExecutor::Fault::SWAP_COMMANDS && shared.fault != ModelExecutor::Fault::STALE_UNIFORMS)
            ++shared.faultPosition; // Not applicable to this command, try the next one.
        if (here && shared.fault == ModelExecutor::Fault::SWAP_COMMANDS)
        {
            // The order of an update and a draw matters only if the draw uses that buffer, so wait for one that does.
            if constexpr (isUpdate)
            {
                held = &command;
                return;
            }
            ++shared.faultPosition;
        }
        if constexpr (isUpdate || std::is_same_v<Command, DestroyBufferCommand>)
        {
            if (held && command.buffer == held->buffer)
                giveUp();
        }
        target->execute(command);
        if constexpr (isDraw)
        {
            if (held && (command.vertexBuffer == held->buffer || (command.indexed && command.indexBuffer == held->buffer)))
            {
                target->execute(*held);
                held = nullptr;
                shared.faultHappened = true;
            }
        }
    }
    /** No draw used the buffer in time: executes the update where it still changes nothing and tries a later one. */
    void giveUp()
    {
        target->execute(*held);
        held = nullptr;
        ModelExecutor::shared().faultPosition = position;
    }
    void reportCorruptPacket(uint32_t type, uint32_t size) { target->reportCorruptPacket(type, size); }

    ModelExecutor* target;
    int& position;
    const UpdateBufferCommand* held;
};

} // namespace

void ModelExecutor::execute(FramePacket& packet)
{
    auto& state = shared();
    while (state.blocked)
        std::this_thread::yield();
    if (_random)
    {
        _random = _random * 1103515245u + 12345u;
        std::this_thread::sleep_for(std::chrono::microseconds(_random / 65536 % 200));
    }
    state.threads.insert(std::this_thread::get_id());
    _packet = &packet;
    if (state.fault == Fault::NONE)
    {
        packet.replay(*this);
    }
    else
    {
        FaultyReplay replay{this, _position, nullptr};
        packet.replay(replay);
        if (replay.held)
            replay.giveUp();
    }
    _packet = nullptr;
    ++state.packetsExecuted;
}

void ModelExecutor::reportCorruptPacket(uint32_t type, uint32_t size)
{
    error("corrupt packet, type " + std::to_string(type) + ", size " + std::to_string(size));
}

void ModelExecutor::execute(const CreateBufferCommand& command)
{
    shared().resources += !_buffers.find(command.buffer);
    _buffers.create(command.buffer);
}

void ModelExecutor::execute(const UpdateBufferCommand& command)
{
    auto buffer = _buffers.find(command.buffer);
    if (!buffer)
    {
        error("update of a destroyed buffer");
        return;
    }
    if (command.replaceAll)
        buffer->content.assign(command.size, 0);
    if (command.offset + command.size > buffer->content.size())
    {
        error("buffer update out of range");
        return;
    }
    memcpy(buffer->content.data() + command.offset, command.data, command.size);
    _packet->releasePayload(command.payload);
}

void ModelExecutor::execute(const DestroyBufferCommand& command)
{
    if (!_buffers.find(command.buffer))
        error("buffer destroyed twice");
    else
        --shared().resources;
    _buffers.remove(command.buffer);
}

void ModelExecutor::execute(const CreateTextureCommand& command)
{
    shared().resources += !_textures.find(command.texture);
    auto& texture = _textures.create(command.texture);
    texture.width = command.width;
    texture.height = command.height;
    texture.bytesPerPixel = command.bitsPerElement / 8;
    texture.content.assign(std::size_t(command.width) * command.height * texture.bytesPerPixel, 0xCD);
}

void ModelExecutor::execute(const UploadTextureCommand& command)
{
    auto texture = _textures.find(command.texture);
    if (!texture)
    {
        error("upload to a destroyed texture");
        return;
    }
    if (command.level == 0)
    {
        const std::size_t rowBytes = std::size_t(command.width) * texture->bytesPerPixel;
        for (uint32_t row = 0; row < command.height; ++row)
        {
            auto target = &texture->content[(std::size_t(command.y + row) * texture->width + command.x) * texture->bytesPerPixel];
            if (command.data)
                memcpy(target, static_cast<const unsigned char*>(command.data) + row * rowBytes, rowBytes);
            else
                memset(target, 0, rowBytes);
        }
    }
    _packet->releasePayload(command.payload);
}

void ModelExecutor::execute(const UpdateSamplerCommand& command)
{
    if (!_textures.find(command.texture))
        error("sampler of a destroyed texture");
}

void ModelExecutor::execute(const GenerateMipmapsCommand& command)
{
    if (!_textures.find(command.texture))
        error("mipmaps of a destroyed texture");
}

void ModelExecutor::execute(const DestroyTextureCommand& command)
{
    if (!_textures.find(command.texture))
        error("texture destroyed twice");
    else
        --shared().resources;
    if (_target == command.texture)
        _target = {};
    _textures.remove(command.texture);
}

void ModelExecutor::execute(const CreateProgramCommand& command)
{
    auto& program = _programs.create(command.program);
    const auto& source = *command.source;
    program.source = Hash().bytes(source.vertex.data(), source.vertex.size()).bytes(source.fragment.data(), source.fragment.size()).value();
    // It keeps what it said the first time.
    if (!command.reflection->linked)
        inspectProgram(source, *command.reflection);
}

bool ModelExecutor::inspectProgram(const ProgramSource& source, ProgramReflection& reflection)
{
    if (source.vertex.find("broken") != std::string::npos)
    {
        reflection.log = "model: broken program";
        return true;
    }

    auto add = [](auto& list, const char* name, int location, unsigned int offset, unsigned int size, int count) {
        UniformInfo info;
        info.count = count;
        info.location = location;
        info.bufferOffset = offset;
        info.size = size;
        list.emplace_back(name, info);
        return &list.back().second;
    };
    if (shared().separateStages)
    {
        // Like Metal: locations are byte offsets, and vec3 elements take the space of a vec4.
        reflection.separateStages = true;
        add(reflection.vertexUniforms, "u_MVPMatrix", 0, 0, 64, 1);
        reflection.vertexUniformBytes = 64;
        auto lights = add(reflection.fragmentUniforms, "u_lights", 0, 0, 48, 3);
        lights->needConvert = true;
        lights->componentSize = 4;
        add(reflection.fragmentUniforms, "u_color", 48, 48, 16, 1);
        reflection.fragmentUniformBytes = 64;
    }
    else
    {
        add(reflection.vertexUniforms, "u_MVPMatrix", MVP_LOCATION, 0, 64, 1);
        add(reflection.vertexUniforms, "u_color", COLOR_LOCATION, 64, 16, 1);
        add(reflection.vertexUniforms, "u_texture", TEXTURE_LOCATION, 80, 4, 1);
        add(reflection.vertexUniforms, "u_texture1", TEXTURE1_LOCATION, 84, 4, 1);
        reflection.vertexUniformBytes = UNIFORM_BYTES;
    }
    AttributeBindInfo attribute;
    attribute.attributeName = "a_position";
    attribute.location = 0;
    reflection.attributes.push_back(attribute);
    reflection.linked = true;
    return true;
}

void ModelExecutor::execute(const DestroyProgramCommand& command)
{
    if (!_programs.find(command.program))
        error("program destroyed twice");
    _programs.remove(command.program);
}

uint64_t& ModelExecutor::targetContent()
{
    if (!_target.isValid())
        return _windowContent;
    if (auto texture = _textures.find(_target))
        return texture->drawn;
    error("drawing to a destroyed texture");
    return _lostContent;
}

void ModelExecutor::execute(const BeginPassCommand& command)
{
    _target = command.useColor ? command.color : TextureHandle{};
    if (!command.clearColor)
        return;
    auto& content = targetContent();
    content = Hash().add(1).bytes(command.colorValue, sizeof(command.colorValue)).value();
    shared().trace.push_back(content);
}

void ModelExecutor::execute(const DrawCommand& command)
{
    auto program = _programs.find(command.program);
    auto vertices = _buffers.find(command.vertexBuffer);
    auto indices = command.indexed ? _buffers.find(command.indexBuffer) : nullptr;
    if (!program || !vertices || (command.indexed && !indices))
    {
        error("draw with a destroyed resource");
        return;
    }

    Hash hash;
    hash.add(program->source).bytes(vertices->content.data(), vertices->content.size());
    if (indices)
        hash.bytes(indices->content.data(), indices->content.size());

    std::vector<unsigned char> uniforms(command.vertexUniformBytes);
    memcpy(uniforms.data(), command.vertexUniforms, uniforms.size());
    if (shared().fault == Fault::STALE_UNIFORMS && !_previousUniforms.empty() && _previousUniforms != uniforms && !shared().faultHappened)
    {
        shared().faultHappened = true;
        uniforms = _previousUniforms;
    }
    _previousUniforms = uniforms;
    hash.bytes(uniforms.data(), uniforms.size());

    // The order of the bindings is not part of the contract, the location is.
    std::map<int, const TextureBinding*> bindings;
    for (uint32_t i = 0; i < command.textureCount; ++i)
        bindings[command.textures[i].location] = &command.textures[i];
    for (const auto& item : bindings)
    {
        auto texture = _textures.find(item.second->texture);
        if (!texture)
            error("draw with a destroyed texture");
        hash.add(item.first).add(item.second->slot).add(texture ? texture->hash() : 0);
    }

    const auto& state = *command.state;
    hash.add(state.viewportX).add(state.viewportWidth).add(state.scissorEnabled).add(static_cast<int>(state.scissorX));
    hash.add(state.cullMode).add(state.blendEnabled).add(state.sourceRGBBlendFactor).add(state.depthTestEnabled).add(state.stencilFront.reference);
    hash.add(command.primitive).add(command.indexed).add(command.start).add(command.count);
    hash.add(command.layout ? command.layout->stride : 0);

    auto& content = targetContent();
    content = Hash().add(content).add(hash.value()).value();
    shared().trace.push_back(content);
}

void ModelExecutor::execute(const ReadTextureCommand& command)
{
    auto texture = _textures.find(command.texture);
    if (!texture)
    {
        error("readback of a destroyed texture");
        return;
    }
    const std::size_t size = std::size_t(command.width) * command.height * 4;
    command.result->pixels.reset(std::calloc(size, 1), std::free);
    const uint64_t hash = texture->hash();
    memcpy(command.result->pixels.get(), &hash, std::min(size, sizeof(hash)));
    command.result->width = command.width;
    command.result->height = command.height;
}

void ModelExecutor::execute(const CaptureScreenCommand& command)
{
    const std::size_t size = std::size_t(command.width) * command.height * 4;
    if (!size)
        return;
    command.result->pixels.reset(std::calloc(size, 1), std::free);
    memcpy(command.result->pixels.get(), &targetContent(), std::min(size, sizeof(uint64_t)));
    command.result->width = command.width;
    command.result->height = command.height;
}

void ModelExecutor::execute(const NativeCallCommand& command)
{
    ++shared().nativeCalls;
    for (auto texture : command.call->textures)
        if (!_textures.find(texture))
            error("native call with a destroyed texture");
    command.call->execute(NativeRenderContext());
    shared().trace.push_back(Hash().add(2).value());
}
