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


#include "CommandBuffer.h"
#include "Buffer.h"
#include "Device.h"
#include "Program.h"
#include "Texture.h"
#include "base/CCRefPtr.h"
#include "thread/FrameScheduler.h"

#include <cstring>

CC_BACKEND_BEGIN

namespace {

FrameScheduler& scheduler()
{
    return Device::getInstance()->scheduler();
}

DrawState::Stencil toStencil(const StencilDescriptor& descriptor, uint32_t reference)
{
    return {descriptor.stencilFailureOperation, descriptor.depthFailureOperation, descriptor.depthStencilPassOperation,
        descriptor.stencilCompareFunction, descriptor.readMask, descriptor.writeMask, reference};
}

TextureHandle prepareAttachment(TextureBackend* texture)
{
    if (!texture)
        return {};
    texture->ensureContent();
    return texture->getHandle();
}

} // namespace

CommandBuffer::CommandBuffer()
: _state(new DrawState{})
, _recordedState(new DrawState{})
{
    _state->winding = Winding::COUNTER_CLOCK_WISE;
    setBlend(BlendDescriptor());
    setDepthStencil(nullptr);
}

CommandBuffer::~CommandBuffer() = default;

void CommandBuffer::beginFrame()
{
    scheduler().beginFrame();
}

void CommandBuffer::beginRenderPass(const RenderPassDescriptor& descriptor)
{
    if (descriptor.needClearColor || descriptor.needClearDepth || descriptor.needClearStencil)
    {
        recordPass(descriptor);
        // The clear applies once; later draws only care about the attachments.
        _pass = descriptor;
        _pass.needClearColor = _pass.needClearDepth = _pass.needClearStencil = false;
        _passChanged = false;
        return;
    }
    const bool same = _pass.needColorAttachment == descriptor.needColorAttachment && _pass.colorAttachmentsTexture[0] == descriptor.colorAttachmentsTexture[0] && _pass.depthTestEnabled == descriptor.depthTestEnabled && _pass.depthAttachmentTexture == descriptor.depthAttachmentTexture && _pass.stencilTestEnabled == descriptor.stencilTestEnabled && _pass.stencilAttachmentTexture == descriptor.stencilAttachmentTexture;
    if (same)
        return;
    _pass = descriptor;
    _passChanged = true;
}

void CommandBuffer::recordPass(const RenderPassDescriptor& descriptor)
{
    const auto color = descriptor.needColorAttachment ? prepareAttachment(descriptor.colorAttachmentsTexture[0]) : TextureHandle{};
    const auto depth = descriptor.depthTestEnabled ? prepareAttachment(descriptor.depthAttachmentTexture) : TextureHandle{};
    const auto stencil = descriptor.stencilTestEnabled ? prepareAttachment(descriptor.stencilAttachmentTexture) : TextureHandle{};
    auto command = scheduler().packet().push<BeginPassCommand>();
    if (!command)
        return;
    command->color = color;
    command->depth = depth;
    command->stencil = stencil;
    command->useColor = descriptor.needColorAttachment;
    command->useDepth = descriptor.depthTestEnabled;
    command->useStencil = descriptor.stencilTestEnabled;
    command->clearColor = descriptor.needClearColor;
    command->clearDepth = descriptor.needClearDepth;
    command->clearStencil = descriptor.needClearStencil;
    std::copy(descriptor.clearColorValue.begin(), descriptor.clearColorValue.end(), command->colorValue);
    command->depthValue = descriptor.clearDepthValue;
    command->stencilValue = static_cast<uint32_t>(descriptor.clearStencilValue);
}

void CommandBuffer::setViewport(int x, int y, unsigned int w, unsigned int h)
{
    _state->viewportX = x;
    _state->viewportY = y;
    _state->viewportWidth = w;
    _state->viewportHeight = h;
    _stateChanged = true;
}

void CommandBuffer::setCullMode(CullMode mode)
{
    _state->cullMode = mode;
    _stateChanged = true;
}

void CommandBuffer::setWinding(Winding winding)
{
    _state->winding = winding;
    _stateChanged = true;
}

void CommandBuffer::setBlend(const BlendDescriptor& blend)
{
    // Called for every batch, and most batches blend like the one before.
    if (_state->blendEnabled == static_cast<uint32_t>(blend.blendEnabled) && _state->writeMask == blend.writeMask && _state->rgbBlendOperation == blend.rgbBlendOperation && _state->alphaBlendOperation == blend.alphaBlendOperation && _state->sourceRGBBlendFactor == blend.sourceRGBBlendFactor && _state->destinationRGBBlendFactor == blend.destinationRGBBlendFactor && _state->sourceAlphaBlendFactor == blend.sourceAlphaBlendFactor && _state->destinationAlphaBlendFactor == blend.destinationAlphaBlendFactor)
        return;
    _stateChanged = true;
    _state->blendEnabled = blend.blendEnabled;
    _state->writeMask = blend.writeMask;
    _state->rgbBlendOperation = blend.rgbBlendOperation;
    _state->alphaBlendOperation = blend.alphaBlendOperation;
    _state->sourceRGBBlendFactor = blend.sourceRGBBlendFactor;
    _state->destinationRGBBlendFactor = blend.destinationRGBBlendFactor;
    _state->sourceAlphaBlendFactor = blend.sourceAlphaBlendFactor;
    _state->destinationAlphaBlendFactor = blend.destinationAlphaBlendFactor;
}

void CommandBuffer::setDepthStencil(const DepthStencilDescriptor* descriptor)
{
    static const DepthStencilDescriptor disabled;
    const auto& source = descriptor ? *descriptor : disabled;
    _state->depthTestEnabled = source.depthTestEnabled;
    _state->depthWriteEnabled = source.depthWriteEnabled;
    _state->depthCompare = source.depthCompareFunction;
    _state->stencilTestEnabled = source.stencilTestEnabled;
    _state->stencilFront = toStencil(source.frontFaceStencil, _state->stencilFront.reference);
    _state->stencilBack = toStencil(source.backFaceStencil, _state->stencilBack.reference);
    _stateChanged = true;
}

void CommandBuffer::setLineWidth(float lineWidth)
{
    _state->lineWidth = lineWidth;
    _stateChanged = true;
}

void CommandBuffer::setScissorRect(bool isEnabled, float x, float y, float width, float height)
{
    _state->scissorEnabled = isEnabled;
    // A disabled scissor's rectangle must not make otherwise equal states differ.
    _state->scissorX = isEnabled ? x : 0.0f;
    _state->scissorY = isEnabled ? y : 0.0f;
    _state->scissorWidth = isEnabled ? width : 0.0f;
    _state->scissorHeight = isEnabled ? height : 0.0f;
    _stateChanged = true;
}

void CommandBuffer::setStencilReferenceValue(unsigned int value)
{
    setStencilReferenceValue(value, value);
}

void CommandBuffer::setStencilReferenceValue(unsigned int frontRef, unsigned int backRef)
{
    _state->stencilFront.reference = frontRef;
    _state->stencilBack.reference = backRef;
    _stateChanged = true;
}

void CommandBuffer::drawArrays(PrimitiveType primitiveType, std::size_t start, std::size_t count)
{
    draw(primitiveType, false, IndexFormat::U_SHORT, start, count);
}

void CommandBuffer::drawElements(PrimitiveType primitiveType, IndexFormat indexType, std::size_t count, std::size_t offset)
{
    draw(primitiveType, true, indexType, offset, count);
}

void CommandBuffer::draw(PrimitiveType primitiveType, bool indexed, IndexFormat indexFormat, std::size_t start, std::size_t count)
{
    if (!_programState || !_vertexBuffer || (indexed && !_indexBuffer) || !count)
        return;

    // Everything that can submit the packet comes first, so all pointers below belong to the same one.
    if (_passChanged)
    {
        recordPass(_pass);
        _passChanged = false;
    }
    const auto& snapshot = _programState->record();
    if (!snapshot.valid)
        return;

    auto& packet = scheduler().packet();
    if (_statePacket != packet.serial || (_stateChanged && std::memcmp(_state.get(), _recordedState.get(), sizeof(DrawState)) != 0))
    {
        auto memory = packet.copyData(_state.get(), sizeof(DrawState));
        if (!memory)
            return;
        _sharedState = reinterpret_cast<const DrawState*>(memory);
        *_recordedState = *_state;
        _statePacket = packet.serial;
    }
    _stateChanged = false;

    auto command = packet.push<DrawCommand>();
    if (!command)
        return;
    const auto layout = _programState->readVertexLayout();
    command->program = _programState->getProgram()->getHandle();
    command->vertexBuffer = _vertexBuffer->getHandle();
    if (indexed)
        command->indexBuffer = _indexBuffer->getHandle();
    command->layout = layout && layout->isValid() ? layout->getShared() : nullptr;
    command->state = _sharedState;
    command->vertexUniforms = snapshot.vertexUniforms;
    command->fragmentUniforms = snapshot.fragmentUniforms;
    command->textures = snapshot.textures;
    command->vertexUniformBytes = snapshot.vertexUniformBytes;
    command->fragmentUniformBytes = snapshot.fragmentUniformBytes;
    command->textureCount = snapshot.textureCount;
    command->primitive = primitiveType;
    command->indexFormat = indexFormat;
    command->indexed = indexed;
    command->start = static_cast<uint32_t>(start);
    command->count = static_cast<uint32_t>(count);
}

void CommandBuffer::endRenderPass()
{
    _vertexBuffer = nullptr;
    _indexBuffer = nullptr;
    _programState = nullptr;
}

void CommandBuffer::present()
{
    scheduler().packet().push<PresentCommand>();
}

void CommandBuffer::endFrame()
{
    scheduler().endFrame();
}

void CommandBuffer::captureScreen(std::function<void(const std::shared_ptr<void>&, int, int)> callback, uint32_t width, uint32_t height)
{
    auto result = std::make_shared<ReadbackResult>();
    result->callback = [callback = std::move(callback)](const std::shared_ptr<void>& pixels, std::size_t width, std::size_t height) {
        if (callback)
            callback(pixels, static_cast<int>(width), static_cast<int>(height));
    };
    auto& packet = scheduler().packet();
    if (auto command = packet.push<CaptureScreenCommand>())
    {
        command->width = width;
        command->height = height;
        command->result = result.get();
    }
    packet.addReadback(std::move(result));
}

void CommandBuffer::callNative(const std::vector<TextureBackend*>& textures, const std::vector<Buffer*>& buffers, const std::function<void(const NativeRenderContext&)>& execute)
{
    struct Call : NativeCall
    {
        // Released on the main thread when the packet is recycled, after the call has run.
        std::vector<RefPtr<TextureBackend>> keptTextures;
        std::vector<RefPtr<Buffer>> keptBuffers;
    };
    auto call = std::make_shared<Call>();
    call->execute = execute;
    for (auto texture : textures)
    {
        call->textures.push_back(prepareAttachment(texture));
        call->keptTextures.emplace_back(texture);
    }
    for (auto buffer : buffers)
    {
        call->buffers.push_back(buffer ? buffer->getHandle() : BufferHandle{});
        call->keptBuffers.emplace_back(buffer);
    }
    if (_passChanged)
    {
        recordPass(_pass);
        _passChanged = false;
    }
    auto& packet = scheduler().packet();
    if (auto command = packet.push<NativeCallCommand>())
        command->call = call.get();
    packet.keepAlive(std::move(call));
}

CC_BACKEND_END
