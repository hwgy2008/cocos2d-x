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
 
#include "renderer/backend/ProgramState.h"
#include "renderer/backend/ProgramCache.h"
#include "renderer/backend/Program.h"
#include "renderer/backend/Texture.h"
#include "renderer/backend/Types.h"
#include "renderer/backend/Device.h"
#include "renderer/backend/Texture.h"
#include "renderer/backend/thread/FrameScheduler.h"
#include "base/ccMacros.h"

#include <algorithm>
#include <cstring>


CC_BACKEND_BEGIN

//static field
std::vector<ProgramState::AutoBindingResolver*> ProgramState::_customAutoBindingResolvers;

TextureInfo::TextureInfo(const std::vector<uint32_t>& _slots, const std::vector<backend::TextureBackend*> _textures)
: slot(_slots)
, textures(_textures)
{
    retainTextures();
}

TextureInfo::TextureInfo(const TextureInfo &other)
    : slot(other.slot)
    , textures(other.textures)
{
    retainTextures();
}

TextureInfo::~TextureInfo()
{
    releaseTextures();
}

void TextureInfo::retainTextures()
{
    for (auto& texture : textures)
        CC_SAFE_RETAIN(texture);
}

void TextureInfo::releaseTextures()
{
    for (auto& texture : textures)
        CC_SAFE_RELEASE(texture);
}

TextureInfo& TextureInfo::operator=(TextureInfo&& rhs)
{
    if (this != &rhs)
    {
        slot = rhs.slot;
        
        rhs.retainTextures();
        releaseTextures();
        textures = rhs.textures;
        
        //release the textures before cleaning the vertor
        rhs.releaseTextures();
        rhs.textures.clear();

    }
    return *this;
}

TextureInfo& TextureInfo::operator=(const TextureInfo& rhs)
{
    if (this != &rhs)
    {
        const auto previous = std::move(textures);
        slot = rhs.slot;
        textures = rhs.textures;
        retainTextures();
        for (auto texture : previous) CC_SAFE_RELEASE(texture);
    }
    return *this;
}

ProgramState::ProgramState(Program* program)
{
    init(program);
}

bool ProgramState::init(Program* program)
{
    CC_SAFE_RETAIN(program);
    _program = program;
    _separateStages = _program->hasSeparateStages();
    allocateUniforms(_program->getUniformBufferSize(ShaderStage::VERTEX), _program->getUniformBufferSize(ShaderStage::FRAGMENT));
    return true;
}

void ProgramState::allocateUniforms(std::size_t vertexSize, std::size_t fragmentSize)
{
    _vertexUniformBufferSize = vertexSize;
    _fragmentUniformBufferSize = fragmentSize;
    const std::size_t fragmentOffset = (vertexSize + 15) & ~std::size_t(15);
    const std::size_t size = fragmentOffset + fragmentSize;
    _vertexUniformBuffer = size <= INLINE_UNIFORM_BYTES ? _inlineUniforms : new char[size];
    memset(_vertexUniformBuffer, 0, size);
    if (fragmentSize) _fragmentUniformBuffer = _vertexUniformBuffer + fragmentOffset;
}

ProgramState::ProgramState()
{
}

ProgramState::~ProgramState()
{
    for (auto& bound : _textures) CC_SAFE_RELEASE(bound.texture);
    CC_SAFE_RELEASE(_program);
    if (_vertexUniformBuffer != _inlineUniforms) CC_SAFE_DELETE_ARRAY(_vertexUniformBuffer);
}

bool ProgramState::hasSameContent(const ProgramState& other) const
{
    if (this == &other)
        return true;
    if (_program != other._program || _callbackUniforms || other._callbackUniforms || _textures.size() != other._textures.size())
        return false;
    const auto isSame = [](const BoundTexture& a, const BoundTexture& b) {
        return a.texture == b.texture && a.location == b.location && a.slot == b.slot && a.element == b.element && a.stage == b.stage;
    };
    if (!std::equal(_textures.begin(), _textures.end(), other._textures.begin(), isSame))
        return false;
    const bool isShared = _contentId && _contentId == other._contentId && _contentSize == _vertexUniformBufferSize;
    if (isShared && !_fragmentUniformBufferSize)
        return true;
    return (!_vertexUniformBufferSize || std::memcmp(_vertexUniformBuffer, other._vertexUniformBuffer, _vertexUniformBufferSize) == 0)
        && (!_fragmentUniformBufferSize || std::memcmp(_fragmentUniformBuffer, other._fragmentUniformBuffer, _fragmentUniformBufferSize) == 0);
}

ProgramState *ProgramState::clone() const
{
    ProgramState *cp = new ProgramState();
    cp->_program = _program;
    cp->_separateStages = _separateStages;
    cp->_textures = _textures;
    for (auto& bound : cp->_textures) CC_SAFE_RETAIN(bound.texture);
    cp->_vertexLayout = _vertexLayoutShared ? _vertexLayout : getVertexLayout();
    cp->_vertexLayoutShared = _vertexLayoutShared;
    if (_callbackUniforms) cp->_callbackUniforms.reset(new CallbackUniforms(*_callbackUniforms));
    if (_autoBindings) cp->_autoBindings.reset(new std::unordered_map<std::string, std::string>(*_autoBindings));
    cp->allocateUniforms(_vertexUniformBufferSize, _fragmentUniformBufferSize);
    memcpy(cp->_vertexUniformBuffer, _vertexUniformBuffer, _vertexUniformBufferSize);
    if (_fragmentUniformBufferSize) memcpy(cp->_fragmentUniformBuffer, _fragmentUniformBuffer, _fragmentUniformBufferSize);
    CC_SAFE_RETAIN(cp->_program);

    return cp;
}

const std::shared_ptr<VertexLayout>& ProgramState::getVertexLayout() const
{
    if (!_vertexLayout || _vertexLayoutShared)
    {
        _vertexLayout = _vertexLayout ? std::make_shared<VertexLayout>(*_vertexLayout) : std::make_shared<VertexLayout>();
        _vertexLayoutShared = false;
    }
    return _vertexLayout;
}

void ProgramState::shareVertexLayout(const std::shared_ptr<VertexLayout>& layout)
{
    _vertexLayout = layout;
    _vertexLayoutShared = true;
}

backend::UniformLocation ProgramState::getUniformLocation(backend::Uniform name) const
{
    return _program->getUniformLocation(name);
}

backend::UniformLocation ProgramState::getUniformLocation(const std::string& uniform) const
{
    return _program->getUniformLocation(uniform);
}

void ProgramState::setCallbackUniform(const backend::UniformLocation& uniformLocation,const UniformCallback& callback)
{
    if (!_callbackUniforms) _callbackUniforms.reset(new CallbackUniforms());
    (*_callbackUniforms)[uniformLocation] = callback;
}

const std::unordered_map<UniformLocation, ProgramState::UniformCallback, UniformLocation>& ProgramState::getCallbackUniforms() const
{
    static const CallbackUniforms none;
    return _callbackUniforms ? *_callbackUniforms : none;
}

void ProgramState::setUniform(const backend::UniformLocation& uniformLocation, const void* data, std::size_t size)
{
    switch (uniformLocation.shaderStage)
    {
        case backend::ShaderStage::VERTEX:
            setVertexUniform(uniformLocation.location[0], data, size, uniformLocation.location[1]);
            break;
        case backend::ShaderStage::FRAGMENT:
            setFragmentUniform(uniformLocation.location[1], data, size);
            break;
        case backend::ShaderStage::VERTEX_AND_FRAGMENT:
            setVertexUniform(uniformLocation.location[0], data, size, uniformLocation.location[1]);
            setFragmentUniform(uniformLocation.location[1], data, size);
            break;
        default:
            break;
    }
}

void ProgramState::write(char* buffer, std::size_t bufferSize, std::size_t offset, const void* data, std::size_t size)
{
    if (offset > bufferSize || size > bufferSize - offset)
    {
        CCLOGERROR("cocos2d: uniform data of %d bytes at offset %d does not fit the program's %d bytes", static_cast<int>(size), static_cast<int>(offset), static_cast<int>(bufferSize));
        CCASSERT(false, "uniform data does not fit the program");
        return;
    }
    memcpy(buffer + offset, data, size);
    _snapshotPacket = 0;
    _contentId = 0;
}

void ProgramState::convertAndCopyUniformData(const backend::UniformInfo& uniformInfo, const void* srcData, std::size_t srcSize, char* buffer, std::size_t bufferSize)
{
    // Every element is a vec3 or a column of a mat3 in the source and takes the space of a vec4 in the buffer.
    const std::size_t componentSize = uniformInfo.componentSize;
    const std::size_t sourceStride = 3 * componentSize, targetStride = 4 * componentSize;
    const std::size_t vectors = std::size_t(uniformInfo.count) * (uniformInfo.isMatrix ? 3 : 1);
    std::vector<char> converted(vectors * targetStride, 0);
    for (std::size_t i = 0; i < vectors && (i + 1) * sourceStride <= srcSize; ++i)
        memcpy(&converted[i * targetStride], static_cast<const char*>(srcData) + i * sourceStride, sourceStride);
    write(buffer, bufferSize, uniformInfo.location, converted.data(), std::min<std::size_t>(converted.size(), uniformInfo.size));
}

void ProgramState::setUniformInStage(ShaderStage stage, int location, const void* data, std::size_t size)
{
    const bool vertex = stage == ShaderStage::VERTEX;
    auto buffer = vertex ? _vertexUniformBuffer : _fragmentUniformBuffer;
    const auto bufferSize = vertex ? _vertexUniformBufferSize : _fragmentUniformBufferSize;
    const auto& uniformInfo = _program->getActiveUniformInfo(stage, location);
    if (uniformInfo.needConvert) convertAndCopyUniformData(uniformInfo, data, size, buffer, bufferSize);
    else write(buffer, bufferSize, location, data, size);
}

void ProgramState::setVertexUniform(int location, const void* data, std::size_t size, std::size_t offset)
{
    if (location < 0) return;
    if (_separateStages) setUniformInStage(ShaderStage::VERTEX, location, data, size);
    else write(_vertexUniformBuffer, _vertexUniformBufferSize, offset, data, size);
}

void ProgramState::setFragmentUniform(int location, const void* data, std::size_t size)
{
    if (location < 0 || !_separateStages) return;
    setUniformInStage(ShaderStage::FRAGMENT, location, data, size);
}

const ProgramState::Snapshot& ProgramState::record()
{
    // The callbacks usually write a value that differs from draw to draw.
    if (_callbackUniforms)
        for (auto& callback : *_callbackUniforms) callback.second(this, callback.first);

    auto device = Device::getInstance();
    auto& scheduler = device->scheduler();
    const bool texturesReady = !device->hasUndefinedTextures();
    if (_snapshotPacket == scheduler.recordingSerial() && texturesReady) return _snapshot;

    if (!texturesReady)
        for (const auto& bound : _textures)
            if (bound.texture) bound.texture->ensureContent();
    if (_snapshotPacket == scheduler.recordingSerial()) return _snapshot;

    // Giving a texture content can submit the packet, so it is looked up only now.
    auto& packet = scheduler.packet();
    auto bindings = reinterpret_cast<TextureBinding*>(packet.allocateData(_textures.size() * sizeof(TextureBinding)));
    _snapshot.vertexUniforms = _program->shareUniforms(packet, _vertexUniformBuffer, _vertexUniformBufferSize, _contentSize == _vertexUniformBufferSize ? _contentId : 0);
    _snapshot.vertexUniformBytes = static_cast<uint32_t>(_vertexUniformBufferSize);
    _snapshot.fragmentUniformBytes = static_cast<uint32_t>(_fragmentUniformBufferSize);
    _snapshot.fragmentUniforms = _fragmentUniformBufferSize ? packet.copyData(_fragmentUniformBuffer, _fragmentUniformBufferSize) : nullptr;
    _snapshot.textures = bindings;
    _snapshot.valid = bindings && _snapshot.vertexUniforms && (!_fragmentUniformBufferSize || _snapshot.fragmentUniforms);
    _snapshot.textureCount = 0;
    _snapshotPacket = packet.serial;
    if (!_snapshot.valid) return _snapshot;

    for (const auto& bound : _textures)
    {
        if (bound.texture)
            bindings[_snapshot.textureCount++] = {bound.texture->getHandle(), bound.location, bound.slot, bound.element, bound.elementCount, bound.stage};
    }
    return _snapshot;
}

void ProgramState::setTexture(const backend::UniformLocation& uniformLocation, uint32_t slot, backend::TextureBackend* texture)
{
    switch (uniformLocation.shaderStage)
    {
        case backend::ShaderStage::VERTEX:
            setTexturesInStage(ShaderStage::VERTEX, uniformLocation.location[0], &slot, &texture, 1);
            break;
        case backend::ShaderStage::FRAGMENT:
            setTexturesInStage(ShaderStage::FRAGMENT, uniformLocation.location[1], &slot, &texture, 1);
            break;
        case backend::ShaderStage::VERTEX_AND_FRAGMENT:
            setTexturesInStage(ShaderStage::VERTEX, uniformLocation.location[0], &slot, &texture, 1);
            setTexturesInStage(ShaderStage::FRAGMENT, uniformLocation.location[1], &slot, &texture, 1);
            break;
        default:
            break;
    }
}

void ProgramState::setTextureArray(const backend::UniformLocation& uniformLocation, const std::vector<uint32_t>& slots, const std::vector<backend::TextureBackend*> textures)
{
    assert(slots.size() == textures.size());
    const auto count = std::min(slots.size(), textures.size());
    switch (uniformLocation.shaderStage)
    {
        case backend::ShaderStage::VERTEX:
            setTexturesInStage(ShaderStage::VERTEX, uniformLocation.location[0], slots.data(), textures.data(), count);
            break;
        case backend::ShaderStage::FRAGMENT:
            setTexturesInStage(ShaderStage::FRAGMENT, uniformLocation.location[1], slots.data(), textures.data(), count);
            break;
        case backend::ShaderStage::VERTEX_AND_FRAGMENT:
            setTexturesInStage(ShaderStage::VERTEX, uniformLocation.location[0], slots.data(), textures.data(), count);
            setTexturesInStage(ShaderStage::FRAGMENT, uniformLocation.location[1], slots.data(), textures.data(), count);
            break;
        default:
            break;
    }
}

void ProgramState::setTexturesInStage(ShaderStage stage, int location, const uint32_t* slots, backend::TextureBackend* const* textures, std::size_t count)
{
    if (location < 0) return;

    auto isHere = [stage, location](const BoundTexture& bound) { return bound.location == location && bound.stage == stage; };
    auto existing = std::find_if(_textures.begin(), _textures.end(), isHere);
    if (count == 1 && existing != _textures.end() && existing->elementCount == 1)
    {
        if (existing->texture == textures[0] && existing->slot == slots[0]) return;
        CC_SAFE_RETAIN(textures[0]);
        CC_SAFE_RELEASE(existing->texture);
        existing->texture = textures[0];
        existing->slot = slots[0];
    }
    else
    {
        for (std::size_t i = 0; i < count; ++i) CC_SAFE_RETAIN(textures[i]);
        for (auto& bound : _textures)
            if (isHere(bound)) CC_SAFE_RELEASE(bound.texture);
        _textures.shrink(std::remove_if(_textures.begin(), _textures.end(), isHere) - _textures.begin());
        for (std::size_t i = 0; i < count; ++i)
            _textures.push_back({textures[i], location, slots[i], static_cast<uint16_t>(i), static_cast<uint16_t>(count), stage});
    }
    if (auto& infos = _textureInfos[static_cast<int>(stage)])
        (*infos)[location] = TextureInfo(std::vector<uint32_t>(slots, slots + count), std::vector<backend::TextureBackend*>(textures, textures + count));
    _snapshotPacket = 0;
}

const std::unordered_map<int, TextureInfo>& ProgramState::getTextureInfos(ShaderStage stage) const
{
    auto& infos = _textureInfos[static_cast<int>(stage)];
    if (!infos)
    {
        infos.reset(new std::unordered_map<int, TextureInfo>());
        for (const auto& bound : _textures)
        {
            if (bound.stage != stage) continue;
            auto& info = (*infos)[bound.location];
            info.slot.push_back(bound.slot);
            info.textures.push_back(bound.texture);
            CC_SAFE_RETAIN(bound.texture);
        }
    }
    return *infos;
}

void ProgramState::setParameterAutoBinding(const std::string &uniform, const std::string &autoBinding)
{
    if (!_autoBindings) _autoBindings.reset(new std::unordered_map<std::string, std::string>());
    _autoBindings->emplace(uniform, autoBinding);
    applyAutoBinding(uniform, autoBinding);
}

void ProgramState::applyAutoBinding(const std::string &uniformName, const std::string &autoBinding)
{
    bool resolved = false;
    for (const auto resolver : _customAutoBindingResolvers)
    {
        resolved = resolver->resolveAutoBinding(this, uniformName, autoBinding);
        if (resolved) break;
    }
}

ProgramState::AutoBindingResolver::AutoBindingResolver()
{
    _customAutoBindingResolvers.emplace_back(this);
}

ProgramState::AutoBindingResolver::~AutoBindingResolver()
{
    auto &list = _customAutoBindingResolvers;
    list.erase(std::remove(list.begin(), list.end(), this), list.end());
}

void ProgramState::getVertexUniformBuffer(char** buffer, std::size_t& size) const
{
    *buffer = _vertexUniformBuffer;
    size = _vertexUniformBufferSize;
}

void ProgramState::getFragmentUniformBuffer(char** buffer, std::size_t& size) const
{
    *buffer = _fragmentUniformBuffer;
    size = _fragmentUniformBufferSize;
}

CC_BACKEND_END

