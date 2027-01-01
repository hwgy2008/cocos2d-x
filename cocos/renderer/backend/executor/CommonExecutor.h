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

#pragma once

#include "CommandRules.h"
#include "ErrorLog.h"
#include "PassPlanner.h"
#include "SamplerRules.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

CC_BACKEND_BEGIN

// What every backend has to know about a resource. Its own types add the graphics objects.

struct CommonBuffer
{
    BufferType type = BufferType::VERTEX;
    uint32_t size = 0; ///< 0 until it gets content.
    bool isStream = false; ///< See BufferUsage::STREAM.
    uint64_t lastFrame = UINT64_MAX; ///< In which the content can be drawn. Only streams have one.
};

struct CommonTexture
{
    TextureType type = TextureType::TEXTURE_2D;
    PixelFormat format = PixelFormat::NONE;
    TextureUsage usage = TextureUsage::READ;
    uint32_t width = 0, height = 0;
    uint32_t bitsPerElement = 0;
    SamplerDescriptor sampler; ///< What is possible of what the game wants.
    bool hasMipmaps = false;   ///< The game has filled or generated smaller levels. Stays if the texture is defined again.
    bool isFilled = false;     ///< There was an update. Nobody has to know what is in a texture before.

    bool isCube() const { return type == TextureType::TEXTURE_CUBE; }
    uint32_t faces() const { return isCube() ? 6 : 1; }
    bool isPowerOfTwo() const { return isCube() || ((width & (width - 1)) == 0 && (height & (height - 1)) == 0); }
};

struct CommonProgram
{
    struct Sampler
    {
        ShaderStage stage;
        int32_t location; ///< As the main thread knows it.
        uint32_t first;   ///< Position of its first element among the textures of all samplers.
        uint32_t count;
        bool isCube;
    };
    bool isUsable = false; ///< Otherwise the reason was reported when it was created.
    bool needsAttributes = false;
    bool hasSeparateStages = false; ///< Otherwise a location means the same in both.
    uint32_t vertexUniformBytes = 0, fragmentUniformBytes = 0;
    std::vector<Sampler> samplers;
    uint32_t textureCount = 0; ///< Of all samplers.

    void addSampler(ShaderStage stage, int32_t location, uint32_t count, bool isCube)
    {
        samplers.push_back({stage, location, textureCount, count, isCube});
        textureCount += count;
    }
};

/** Why a pass ends. Some backends keep less if nobody needs it afterwards. */
enum class PassEnd
{
    NEW_PASS,
    TEXTURE_IS_NEEDED,
    READBACK,
    FRAME,
};

/** What a backend can do or is allowed to, for all that do not say otherwise. */
struct CommonTraits
{
    static constexpr bool ALLOWS_FEEDBACK = false;      ///< Draws can read the texture they change. What they see is not defined.
    static constexpr bool REPEATS_ANY_SIZE = false;     ///< Also textures whose size is not a power of two.
    static constexpr bool CLEARS_INSIDE_PASSES = true;  ///< Otherwise only when they begin.
    static constexpr bool RUNS_NATIVE_CALLS = true;
};

/**
 * The part of an executor that is the same for every graphics API: it finds the resources commands name, checks what they want
 * and decides what happens to those that make no sense, and when passes begin and end. The backend gets only what is valid and
 * translates it.
 *
 * `Backend` is the class that inherits this. It provides the functions called with backend(), a missing one does not compile.
 * `Types` names its resources and traits. Both are known at compile time, so nothing is called through pointers.
 */
template <typename Backend, typename Types>
class CommonExecutor : public RenderExecutor
{
public:
    using Buffer = typename Types::Buffer;
    using Texture = typename Types::Texture;
    using Program = typename Types::Program;

    static constexpr uint32_t MAX_TEXTURE_UNITS = 16; ///< The game can use. OpenGL ES 2 guarantees half of them.
    static constexpr uint32_t MAX_DRAW_TEXTURES = 32; ///< Of all samplers of a program.

    using RenderExecutor::execute;
    void execute(const CreateBufferCommand& command);
    void execute(const UpdateBufferCommand& command);
    void execute(const DestroyBufferCommand& command);
    void execute(const CreateTextureCommand& command);
    void execute(const UploadTextureCommand& command);
    void execute(const UpdateSamplerCommand& command);
    void execute(const GenerateMipmapsCommand& command);
    void execute(const DestroyTextureCommand& command);
    void execute(const CreateProgramCommand& command);
    void execute(const DestroyProgramCommand& command);
    void execute(const BeginPassCommand& command);
    void execute(const DrawCommand& command);
    void execute(const ReadTextureCommand& command);
    void execute(const CaptureScreenCommand& command);
    void execute(const SetFrameBufferOnlyCommand& command) { backend().setFrameBufferOnly(command.frameBufferOnly != 0); }
    void execute(const NativeCallCommand& command);
    void execute(const PresentCommand& command);
    void reportCorruptPacket(uint32_t type, uint32_t size) { error("corrupt packet: command type " + std::to_string(type) + ", size " + std::to_string(size)); }

protected:
    /** A draw whose resources all exist and are large enough. */
    struct ResolvedDraw
    {
        struct Image
        {
            Texture* texture;
            uint32_t unit; ///< One that no other texture of the draw has.
        };
        const DrawCommand& command;
        Program& program;
        Buffer& vertexBuffer;
        Buffer* indexBuffer;           ///< nullptr if it does not use indices.
        std::span<const Image> images; ///< One for every element of the samplers, in the order of the program.
        bool hasSameImages;            ///< As the draw before it, and nothing has changed them.
        uint32_t count;
        const PassTarget& target;

        // What of the state matters. Without a depth buffer every fragment passes.
        bool writesColor() const { return target.usesColor; }
        bool testsDepth() const { return target.usesDepth && command.state->depthTestEnabled; }
        bool testsStencil() const { return target.usesStencil && command.state->stencilTestEnabled; }
    };

    explicit CommonExecutor(ExecutorReports& reports)
    : RenderExecutor(reports)
    , _log(reports)
    {
    }

    /** Executes all commands of a packet. What belongs to it is only valid until this returns. */
    void replay(FramePacket& packet)
    {
        _packet = &packet;
        forgetImages();
        packet.replay(*this);
        forgetImages();
        _packet = nullptr;
    }

    // ---- for the backend

    void error(std::string message) { _reports.error(std::move(message)); }
    /** For problems that repeat in every frame. */
    void errorOnce(const std::string& message) { _log.report(message); }

    /** Opens the pass if there is none, so that something can be drawn. False if it cannot be opened, which was reported. */
    bool openPass() { return _passes.isOpen() || openAnnouncedPass(); }
    /** Ends the pass that is open. One that only clears is executed before. The next draw opens it again. */
    void endPass(PassEnd reason);
    /** The same, but a pass that has not begun yet stays as it is. */
    void endOpenPass(PassEnd reason)
    {
        if (_passes.isOpen())
            endPass(reason);
    }
    /** Opens a pass that was announced, for code that uses the graphics API itself after this packet. */
    void settlePass()
    {
        const auto& target = _passes.attachments();
        for (const auto handle : {target.color, target.depth, target.stencil})
            if (handle.isValid() && !_textures.find(handle))
                return; // Nobody draws to it, so this is no mistake.
        openPass();
    }
    /** The pass went away with the device. */
    void forgetPass() { _passes.closed(); }
    /** The textures of the last draw have to be looked up again: something about them has changed. */
    void forgetImages() { _images.bindings = nullptr; }
    /** There is a new device, with which everything can go wrong again. */
    void forgetErrors() { _log.clear(); }
    /** Everything went away with the device. The backend has released what there was. */
    void forgetResources()
    {
        _buffers.clear();
        _textures.clear();
        _programs.clear();
        forgetPass();
        forgetImages();
    }

    /** Memory for pixels that go to the game, nullptr if there is not enough. */
    std::shared_ptr<unsigned char> allocatePixels(uint32_t width, uint32_t height)
    {
        const uint64_t bytes = uint64_t(width) * height * 4;
        std::shared_ptr<unsigned char> pixels;
        if (bytes <= PTRDIFF_MAX)
            pixels.reset(static_cast<unsigned char*>(std::malloc(static_cast<std::size_t>(bytes))), std::free);
        if (!pixels)
            errorOnce("out of memory, pixels cannot be read");
        return pixels;
    }

    const FramePacket& packet() const { return *_packet; }
    const PassPlanner& passes() const { return _passes; }
    /** The number of the frame that is executed. One packet can have several frames, and a frame several packets. */
    uint64_t frame() const { return _frame; }

    ResourceTable<BufferHandle, Buffer> _buffers;
    ResourceTable<TextureHandle, Texture> _textures;
    ResourceTable<ProgramHandle, Program> _programs;

private:
    /** Frees the memory of an update, whatever happens to it. */
    class PayloadGuard
    {
    public:
        PayloadGuard(FramePacket& packet, int32_t payload)
        : _packet(packet)
        , _payload(payload)
        {
        }
        ~PayloadGuard() { _packet.releasePayload(_payload); }
        PayloadGuard(const PayloadGuard&) = delete;
        PayloadGuard& operator=(const PayloadGuard&) = delete;

    private:
        FramePacket& _packet;
        const int32_t _payload;
    };

    Backend& backend() { return static_cast<Backend&>(*this); }
    template <typename Tag, typename Describe>
    void report(Mistake mistake, Handle<Tag> subject, Describe&& describe) { _log.report(mistake, subject, std::forward<Describe>(describe)); }

    void resolveSampler(Texture& texture, const SamplerDescriptor& current, const SamplerDescriptor& change)
    {
        texture.sampler = backend::resolveSampler(current, change, texture.hasMipmaps, Types::Traits::REPEATS_ANY_SIZE || texture.isPowerOfTwo());
    }
    /** Call before the content of a texture changes. */
    void interruptPass(TextureHandle texture)
    {
        forgetImages();
        if (_passes.attachments().contains(texture))
            endPass(PassEnd::TEXTURE_IS_NEEDED);
    }
    void define(TextureHandle handle, Texture& texture, const CommonTexture& definition, bool isNew);
    /** Whether a buffer is a stream whose content was for an earlier frame. */
    bool isOutdated(const Buffer& buffer) const { return buffer.lastFrame < _frame; }
    /** Whether a draw stays inside of its buffers. */
    bool isInRange(const DrawCommand& command, const Buffer& vertexBuffer, const Buffer* indexBuffer);
    /** Reports what is wrong with a draw and returns how many of its vertices can be drawn. */
    uint32_t explainDraw(const DrawCommand& command, const Program& program, const Buffer* vertexBuffer, const Buffer* indexBuffer);
    bool openAnnouncedPass();
    /** Finds the textures of a draw. */
    void resolveImages(const DrawCommand& command, Program& program);
    /** Does it if there is one good texture for every sampler, which is nearly always so. */
    bool resolvePlainImages(const DrawCommand& command, const Program& program);
    /** Does it for everything else. */
    void resolveAnyImages(const DrawCommand& command, Program& program);

    FramePacket* _packet = nullptr;
    uint64_t _frame = 1;
    ErrorLog _log;
    PassPlanner _passes;

    // The last layout whose vertices were measured. None has the number 0.
    struct
    {
        uint32_t id = 0;
        uint32_t vertexBytes = 0;
    } _layout;

    // The textures of the last draw. Many draws have the same ones.
    struct
    {
        std::array<typename ResolvedDraw::Image, MAX_DRAW_TEXTURES> list{};
        const TextureBinding* bindings = nullptr; ///< nullptr if they are not valid any more.
        uint32_t count = 0;
        ProgramHandle program;
        uint64_t submission = 0;
        bool wereSame = false;
    } _images;
};

// ---------------------------------------------------------------------------------------------------- buffers

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const CreateBufferCommand& command)
{
    // What was recorded between the loss of the device and the restoring is created twice.
    if (auto existing = _buffers.find(command.buffer))
        backend().releaseBuffer(command.buffer, *existing);
    _buffers.remove(command.buffer);
    if (!backend().isUsable())
        return;
    auto& buffer = _buffers.create(command.buffer);
    buffer.type = command.type;
    buffer.isStream = command.usage == BufferUsage::STREAM;
    backend().createBuffer(buffer, command);
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const UpdateBufferCommand& command)
{
    const PayloadGuard guard(*_packet, command.payload);
    if (!backend().isUsable())
        return;
    auto buffer = _buffers.find(command.buffer);
    if (!buffer)
        return report(Mistake::DESTROYED_BUFFER, command.buffer, [] { return std::string("update of a destroyed buffer"); });
    if (!command.replaceAll && !rules::isInside(command.offset, command.size, buffer->size))
        return report(Mistake::BUFFER_RANGE, command.buffer, [&] { return "buffer update of " + std::to_string(command.size) + " bytes at " + std::to_string(command.offset) + " exceeds its " + std::to_string(buffer->size) + " bytes"; });
    if (!backend().updateBuffer(*buffer, command) || !command.replaceAll)
        return;
    buffer->size = command.size;
    if (buffer->isStream)
        buffer->lastFrame = _frame;
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const DestroyBufferCommand& command)
{
    auto buffer = _buffers.find(command.buffer);
    if (!buffer)
        return;
    backend().releaseBuffer(command.buffer, *buffer);
    _buffers.remove(command.buffer);
}

// --------------------------------------------------------------------------------------------------- textures

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::define(TextureHandle handle, Texture& texture, const CommonTexture& definition, bool isNew)
{
    const CommonTexture previous = texture;
    static_cast<CommonTexture&>(texture) = definition;
    // An executor cannot know better than the game whether levels it has generated before are still of use.
    texture.hasMipmaps = previous.hasMipmaps;
    texture.isFilled = previous.isFilled;
    resolveSampler(texture, SamplerDescriptor(), definition.sampler);
    backend().defineTexture(handle, texture, previous, isNew);
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const CreateTextureCommand& command)
{
    if (!backend().isUsable())
        return;
    interruptPass(command.texture);
    CommonTexture definition;
    definition.type = command.type;
    definition.format = command.format;
    definition.usage = command.usage;
    definition.width = command.width;
    definition.height = command.height;
    definition.bitsPerElement = command.bitsPerElement;
    definition.sampler = command.sampler;
    auto existing = _textures.find(command.texture);
    define(command.texture, existing ? *existing : _textures.create(command.texture), definition, !existing);
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const UploadTextureCommand& command)
{
    const PayloadGuard guard(*_packet, command.payload);
    if (!backend().isUsable())
        return;
    auto texture = _textures.find(command.texture);
    if (!texture)
        return report(Mistake::DESTROYED_TEXTURE, command.texture, [] { return std::string("upload to a destroyed texture"); });
    if (!command.width || !command.height)
        return;

    // Filling the whole first level with another size defines the texture again, as in OpenGL.
    CommonTexture definition = *texture;
    if (command.wholeLevel && !command.level)
    {
        definition.width = command.width;
        definition.height = command.height;
    }
    const uint32_t width = rules::levelSize(definition.width, command.level), height = rules::levelSize(definition.height, command.level);
    if (command.face >= texture->faces() || command.level >= rules::levelCount(definition.width, definition.height) || !rules::isInside(command.x, command.width, width) || !rules::isInside(command.y, command.height, height))
        return report(Mistake::UPLOAD_RANGE, command.texture, [&] { return "texture update of " + std::to_string(command.width) + "x" + std::to_string(command.height) + " at " + std::to_string(command.x) + "," + std::to_string(command.y) + " does not fit into level " + std::to_string(command.level) + (command.face ? " of side " + std::to_string(command.face) : std::string()) + " of a texture of " + std::to_string(texture->width) + "x" + std::to_string(texture->height); });
    if (command.data)
    {
        const auto needed = rules::imageBytes(texture->format, command.width, command.height);
        if (command.size < needed)
            return report(Mistake::UPLOAD_SIZE, command.texture, [&] { return "texture update of " + std::to_string(command.width) + "x" + std::to_string(command.height) + " has " + std::to_string(command.size) + " bytes, but needs " + std::to_string(needed); });
    }

    interruptPass(command.texture);
    if (definition.width != texture->width || definition.height != texture->height)
        define(command.texture, *texture, definition, false);
    backend().uploadTexture(*texture, command);
    texture->isFilled = true;
    if (command.level > 0)
        texture->hasMipmaps = true;
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const UpdateSamplerCommand& command)
{
    if (!backend().isUsable())
        return;
    auto texture = _textures.find(command.texture);
    if (!texture)
        return report(Mistake::DESTROYED_TEXTURE, command.texture, [] { return std::string("sampler change on a destroyed texture"); });
    forgetImages();
    resolveSampler(*texture, texture->sampler, command.sampler);
    backend().applySampler(*texture);
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const GenerateMipmapsCommand& command)
{
    if (!backend().isUsable())
        return;
    auto texture = _textures.find(command.texture);
    if (!texture)
        return report(Mistake::DESTROYED_TEXTURE, command.texture, [] { return std::string("mipmap generation on a destroyed texture"); });
    if (texture->usage == TextureUsage::RENDER_TARGET || texture->hasMipmaps)
        return;
    interruptPass(command.texture);
    backend().generateMipmaps(*texture);
    texture->hasMipmaps = true;
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const DestroyTextureCommand& command)
{
    auto texture = _textures.find(command.texture);
    if (!texture)
        return;
    interruptPass(command.texture);
    backend().releaseTexture(command.texture, *texture);
    _textures.remove(command.texture);
}

// --------------------------------------------------------------------------------------------------- programs

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const CreateProgramCommand& command)
{
    // What was recorded between the loss of the device and the restoring is created twice.
    if (auto existing = _programs.find(command.program))
        backend().releaseProgram(command.program, *existing);
    _programs.remove(command.program);
    forgetImages();

    auto& reflection = *command.reflection;
    if (!backend().isUsable())
    {
        // The main thread waits for what it says, and creates the program again when there is a device.
        if (!reflection.linked && !inspectProgram(*command.source, reflection))
            return;
        if (!reflection.linked)
            error(reflection.log);
        return;
    }
    auto& program = _programs.create(command.program);
    program.isUsable = backend().createProgram(program, *command.source, reflection);
    if (!program.isUsable)
        return;
    program.vertexUniformBytes = reflection.vertexUniformBytes;
    program.fragmentUniformBytes = reflection.fragmentUniformBytes;
    program.hasSeparateStages = reflection.separateStages;
    // Drivers can list inputs like gl_VertexID too, which have no location.
    program.needsAttributes = std::any_of(reflection.attributes.begin(), reflection.attributes.end(), [](const AttributeBindInfo& attribute) { return attribute.location >= 0; });
    if (program.textureCount > MAX_DRAW_TEXTURES)
    {
        program.isUsable = false;
        error("a program has " + std::to_string(program.textureCount) + " textures, more than the supported " + std::to_string(MAX_DRAW_TEXTURES));
    }
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const DestroyProgramCommand& command)
{
    auto program = _programs.find(command.program);
    if (!program)
        return;
    forgetImages();
    backend().releaseProgram(command.program, *program);
    _programs.remove(command.program);
}

// ----------------------------------------------------------------------------------------------------- passes

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const BeginPassCommand& command)
{
    if (!backend().isUsable())
        return;
    auto next = PassTarget::of(command);
    if (next.depth.isValid() && next.stencil.isValid() && next.depth != next.stencil)
    {
        report(Mistake::SEPARATE_STENCIL, next.depth, [] { return std::string("depth and stencil have to be the same texture, the one for stencil is used"); });
        next.depth = next.stencil;
    }
    const auto clear = PassClear::of(command, next);
    if (!(next == _passes.target()))
        forgetImages(); // Whether a texture can be read depends on what is drawn to.

    if (!_passes.canJoin(next) || (_passes.isOpen() && clear.any() && !Types::Traits::CLEARS_INSIDE_PASSES))
    {
        endPass(PassEnd::NEW_PASS);
        _passes.start(next, clear);
        return;
    }
    _passes.join(next, clear);
    if (_passes.isOpen() && clear.any())
        backend().clearInPass(clear);
}

template <typename Backend, typename Types>
bool CommonExecutor<Backend, Types>::openAnnouncedPass()
{
    const auto& attachments = _passes.attachments();
    Texture* textures[3] = {};
    const TextureHandle handles[] = {attachments.color, attachments.depth, attachments.stencil};
    const auto layoutOf = [](const Texture& texture) { return rules::pixelLayout(texture.format); };
    for (int i = 0; i < 3; ++i)
    {
        if (!handles[i].isValid())
            continue;
        textures[i] = _textures.find(handles[i]);
        if (!textures[i])
            report(Mistake::DESTROYED_TARGET, handles[i], [] { return std::string("draw to a destroyed texture"); });
        else if (textures[i]->isCube() || layoutOf(*textures[i]).isDepth != (i > 0) || layoutOf(*textures[i]).isCompressed() || !backend().canBeTarget(*textures[i]))
            report(Mistake::NO_TARGET, handles[i], [] { return std::string("this texture cannot be drawn to"); });
        else
            continue;
        _passes.dropClear();
        return false;
    }
    if (!backend().beginPass(attachments, textures[0], textures[1] ? textures[1] : textures[2], _passes.clear()))
        return false;
    for (auto texture : textures)
        if (texture)
            texture->isFilled = true;
    _passes.opened();
    return true;
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::endPass(PassEnd reason)
{
    if (!_passes.isOpen() && _passes.clear().any() && backend().isUsable())
        openPass();
    if (_passes.isOpen())
        backend().finishPass(reason);
    _passes.closed();
}

// ------------------------------------------------------------------------------------------------------ draws

template <typename Backend, typename Types>
bool CommonExecutor<Backend, Types>::isInRange(const DrawCommand& command, const Buffer& vertexBuffer, const Buffer* indexBuffer)
{
    // Every draw comes through here, so there are no divisions and few operations with 64 bits.
    if (!vertexBuffer.size || isOutdated(vertexBuffer) || (indexBuffer && isOutdated(*indexBuffer)))
        return false;
    if (!indexBuffer)
    {
        if (!command.layout)
            return true;
        if (_layout.id != command.layout->id)
            _layout = {command.layout->id, rules::vertexBytes(*command.layout)};
        const uint32_t last = command.start + command.count - 1; // There is at least one vertex.
        return last >= command.start && uint64_t(last) * command.layout->stride + _layout.vertexBytes <= vertexBuffer.size;
    }
    const uint32_t shift = command.indexFormat == IndexFormat::U_SHORT ? 1 : 2;
    return !(command.start & ((1u << shift) - 1)) && command.start < indexBuffer->size && command.count <= (indexBuffer->size - command.start) >> shift;
}

template <typename Backend, typename Types>
uint32_t CommonExecutor<Backend, Types>::explainDraw(const DrawCommand& command, const Program& program, const Buffer* vertexBuffer, const Buffer* indexBuffer)
{
    if (!vertexBuffer || (command.indexed && !indexBuffer))
    {
        report(Mistake::DESTROYED_BUFFER, vertexBuffer ? command.indexBuffer : command.vertexBuffer, [] { return std::string("draw with a destroyed buffer"); });
        return 0;
    }
    if (command.vertexUniformBytes != program.vertexUniformBytes || command.fragmentUniformBytes != program.fragmentUniformBytes)
    {
        report(Mistake::UNIFORM_SIZE, command.program, [] { return std::string("uniform data does not match the program"); });
        return 0;
    }
    if (!command.layout && program.needsAttributes)
    {
        report(Mistake::MISSING_LAYOUT, command.program, [] { return std::string("draw without a vertex layout, but its program needs vertices"); });
        return 0;
    }
    if (!vertexBuffer->size || (indexBuffer && !indexBuffer->size))
    {
        report(Mistake::EMPTY_BUFFER, vertexBuffer->size ? command.indexBuffer : command.vertexBuffer, [] { return std::string("draw with a buffer that has no content"); });
        return 0;
    }
    if (isOutdated(*vertexBuffer) || (indexBuffer && isOutdated(*indexBuffer)))
    {
        report(Mistake::OUTDATED_BUFFER, isOutdated(*vertexBuffer) ? command.vertexBuffer : command.indexBuffer, [] { return std::string("draw with a BufferUsage::STREAM buffer that got no content in this frame"); });
        return 0;
    }
    if (indexBuffer)
    {
        if (command.start % rules::indexBytes(command.indexFormat))
            report(Mistake::INDEX_ALIGNMENT, command.indexBuffer, [&] { return "draw starts at byte " + std::to_string(command.start) + " of its index buffer, which is inside an index"; });
        else
            report(Mistake::INDEX_RANGE, command.indexBuffer, [] { return std::string("draw reads past the end of its index buffer"); });
        return 0;
    }
    const uint64_t end = uint64_t(command.start) + command.count;
    const uint32_t vertices = rules::vertexCount(*command.layout, vertexBuffer->size);
    report(Mistake::VERTEX_RANGE, command.vertexBuffer, [&] { return "draw of vertices " + std::to_string(command.start) + " to " + std::to_string(end) + ", but its buffer has " + std::to_string(vertices); });
    return command.start < vertices ? vertices - command.start : 0;
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::resolveImages(const DrawCommand& command, Program& program)
{
    const auto submission = backend().submission();
    static_assert(sizeof(TextureBinding) == 24, "it must not contain padding, because it is compared as bytes");
    // Both lists are in the packet, so the one of the draw before is still there.
    const auto isSame = [](const TextureBinding& a, const TextureBinding& b) { return std::memcmp(&a, &b, sizeof(TextureBinding)) == 0; };
    _images.wereSame = _images.bindings && _images.program == command.program && _images.submission == submission && _images.count == command.textureCount
        && (_images.bindings == command.textures || std::equal(command.textures, command.textures + command.textureCount, _images.bindings, isSame));
    if (_images.wereSame)
        return;
    if (!resolvePlainImages(command, program))
        resolveAnyImages(command, program);
    _images.bindings = command.textures;
    _images.count = command.textureCount;
    _images.program = command.program;
    _images.submission = submission;
}

template <typename Backend, typename Types>
bool CommonExecutor<Backend, Types>::resolvePlainImages(const DrawCommand& command, const Program& program)
{
    if (command.textureCount != program.samplers.size() || command.textureCount != program.textureCount)
        return false;
    uint32_t units = 0;
    const bool toWindow = _passes.attachments().isWindow;
    for (uint32_t i = 0; i < command.textureCount; ++i)
    {
        const auto& binding = command.textures[i];
        const auto& sampler = program.samplers[i];
        const auto texture = _textures.find(binding.texture);
        if (binding.location != sampler.location || binding.element || (program.hasSeparateStages && binding.stage != sampler.stage) || binding.slot >= MAX_TEXTURE_UNITS || (units & (1u << binding.slot)))
            return false;
        if (!texture || !texture->isFilled || texture->isCube() != sampler.isCube || (!toWindow && _passes.attachments().contains(binding.texture)) || !backend().prepareTexture(*texture))
            return false;
        units |= 1u << binding.slot;
        _images.list[i] = {texture, binding.slot};
    }
    return true;
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::resolveAnyImages(const DrawCommand& command, Program& program)
{
    auto& list = _images.list;
    std::fill_n(list.begin(), program.textureCount, typename ResolvedDraw::Image{});
    Texture* first = nullptr; // What a sampler reads that was not set.
    for (uint32_t i = 0; i < command.textureCount; ++i)
    {
        const auto& binding = command.textures[i];
        if (binding.slot >= MAX_TEXTURE_UNITS)
        {
            report(Mistake::TEXTURE_UNIT, binding.texture, [&] { return "texture unit " + std::to_string(binding.slot) + " is not supported"; });
            continue;
        }
        Texture* texture = nullptr;
        if (binding.texture.isValid()) // Otherwise it never got a format.
        {
            texture = _textures.find(binding.texture);
            if (!texture)
            {
                report(Mistake::DESTROYED_TEXTURE, binding.texture, [] { return std::string("draw with a destroyed texture"); });
            }
            else if (_passes.target().contains(binding.texture))
            {
                report(Mistake::TEXTURE_READS_TARGET, binding.texture, [] { return std::string("a texture cannot be read while it is drawn to"); });
                if (!Types::Traits::ALLOWS_FEEDBACK)
                    texture = nullptr;
            }
            else if (_passes.attachments().contains(binding.texture))
            {
                endPass(PassEnd::TEXTURE_IS_NEEDED); // A draw before needed it there, this one does not.
            }
        }
        if (binding.slot == 0)
            first = texture;

        const auto sampler = std::find_if(program.samplers.begin(), program.samplers.end(), [&](const CommonProgram::Sampler& item) { return item.location == binding.location && (item.stage == binding.stage || !program.hasSeparateStages); });
        if (sampler == program.samplers.end() || binding.element >= sampler->count)
            continue;
        if (texture && texture->isCube() != sampler->isCube)
        {
            report(Mistake::TEXTURE_KIND, binding.texture, [&] { return std::string(sampler->isCube ? "a program expects a cube, but gets a flat texture" : "a program expects a flat texture, but gets a cube"); });
            texture = nullptr;
        }
        auto& image = list[sampler->first + binding.element];
        image.texture = texture && texture->isFilled && backend().prepareTexture(*texture) ? texture : &backend().placeholder(sampler->isCube);
        image.unit = binding.slot;
    }

    // Two textures cannot share a unit, whatever the game says. Then one of them gets another unit.
    std::array<const Texture*, MAX_TEXTURE_UNITS> owners{};
    const auto takeUnit = [&owners](typename ResolvedDraw::Image& image) {
        const auto isFree = [&](uint32_t unit) { return !owners[unit] || owners[unit] == image.texture; };
        if (!isFree(image.unit))
            for (image.unit = 0; image.unit < MAX_TEXTURE_UNITS - 1 && !isFree(image.unit);)
                ++image.unit;
        owners[image.unit] = image.texture;
    };
    bool hasMissing = false;
    for (const auto& sampler : program.samplers)
    {
        for (uint32_t i = sampler.first; i < sampler.first + sampler.count; ++i)
        {
            if (list[i].texture)
                takeUnit(list[i]);
            else
                hasMissing = true;
        }
    }
    for (std::size_t s = 0; hasMissing && s < program.samplers.size(); ++s)
    {
        const auto& sampler = program.samplers[s];
        for (uint32_t i = sampler.first; i < sampler.first + sampler.count; ++i)
        {
            if (list[i].texture)
                continue;
            const bool isFirst = first && first->isCube() == sampler.isCube && first->isFilled && backend().prepareTexture(*first);
            list[i] = {isFirst ? first : &backend().placeholder(sampler.isCube), 0};
            takeUnit(list[i]);
        }
    }
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const DrawCommand& command)
{
    if (!backend().isUsable())
        return;
    auto program = _programs.find(command.program);
    if (!program || !program->isUsable || !command.count || !command.state->viewportWidth || !command.state->viewportHeight)
        return; // A failed program was reported before, the others show nothing.
    auto vertexBuffer = _buffers.find(command.vertexBuffer);
    auto indexBuffer = command.indexed ? _buffers.find(command.indexBuffer) : nullptr;
    // Texts are made elsewhere, because functions with strings cost more to enter and every draw comes through here.
    uint32_t count = command.count;
    if (!vertexBuffer || (command.indexed && !indexBuffer) || command.vertexUniformBytes != program->vertexUniformBytes || command.fragmentUniformBytes != program->fragmentUniformBytes
        || (!command.layout && program->needsAttributes) || !isInRange(command, *vertexBuffer, indexBuffer)) [[unlikely]]
    {
        count = explainDraw(command, *program, vertexBuffer, indexBuffer);
        if (!count)
            return;
    }

    // Preparing textures can end the pass, so that comes first.
    if (program->textureCount)
        resolveImages(command, *program);
    if (!openPass())
        return forgetImages(); // The backend does not get them.
    backend().draw({command, *program, *vertexBuffer, indexBuffer, {_images.list.data(), program->textureCount}, program->textureCount && _images.wereSame, count, _passes.target()});
}

// ------------------------------------------------------------------------------- readback, native, present

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const ReadTextureCommand& command)
{
    if (!backend().isUsable())
        return;
    auto texture = _textures.find(command.texture);
    if (!texture)
        return report(Mistake::DESTROYED_TEXTURE, command.texture, [] { return std::string("readback of a destroyed texture"); });
    if (!command.width || !command.height || !rules::isInside(command.x, command.width, texture->width) || !rules::isInside(command.y, command.height, texture->height))
        return report(Mistake::READ_RANGE, command.texture, [&] { return "readback of " + std::to_string(command.width) + "x" + std::to_string(command.height) + " at " + std::to_string(command.x) + "," + std::to_string(command.y) + " from a texture of " + std::to_string(texture->width) + "x" + std::to_string(texture->height); });
    const auto layout = rules::pixelLayout(texture->format);
    if (layout.isDepth || layout.isCompressed() || !layout.bytesPerBlock)
        return report(Mistake::READ_FORMAT, command.texture, [] { return std::string("a texture of this format cannot be read"); });
    endPass(PassEnd::READBACK);
    backend().readTexture(*texture, command);
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const CaptureScreenCommand& command)
{
    if (!backend().isUsable() || !command.width || !command.height)
        return;
    endPass(PassEnd::READBACK);
    backend().captureScreen(command);
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const NativeCallCommand& command)
{
    if constexpr (!Types::Traits::RUNS_NATIVE_CALLS)
    {
        report(Mistake::NATIVE_CALL, TextureHandle(), [] { return std::string("NativeRenderCommand is not executed: it calls OpenGL, but the engine draws with another graphics API"); });
    }
    else if (backend().isUsable())
    {
        std::vector<Texture*> textures;
        std::vector<Buffer*> buffers;
        for (const auto handle : command.call->textures)
            textures.push_back(_textures.find(handle));
        for (const auto handle : command.call->buffers)
        {
            buffers.push_back(_buffers.find(handle));
            if (!buffers.back() || !buffers.back()->isStream)
                continue;
            report(Mistake::NATIVE_CALL, handle, [] { return std::string("NativeRenderCommand does not get a BufferUsage::STREAM buffer: it has no object of its own"); });
            buffers.back() = nullptr;
        }
        backend().callNative(*command.call, textures, buffers);
        forgetImages();
    }
}

template <typename Backend, typename Types>
void CommonExecutor<Backend, Types>::execute(const PresentCommand&)
{
    if (backend().isUsable())
        endPass(PassEnd::FRAME);
    ++_frame;
    backend().present(); // Also without a device: this is where it is asked for again.
}

CC_BACKEND_END
