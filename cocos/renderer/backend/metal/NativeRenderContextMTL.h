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

#include "renderer/backend/NativeRenderContext.h"

#include <vector>

#import <Metal/Metal.h>

CC_BACKEND_BEGIN

/** What NativeRenderCommand receives on Metal: cast the context to this class. */
class NativeRenderContextMTL final : public NativeRenderContext
{
public:
    NativeRenderContextMTL(id<MTLDevice> device, id<MTLCommandBuffer> commandBuffer, id<MTLRenderCommandEncoder> encoder, std::vector<id<MTLTexture>> textures, std::vector<id<MTLBuffer>> buffers)
    : _device(device)
    , _commandBuffer(commandBuffer)
    , _encoder(encoder)
    , _textures(std::move(textures))
    , _buffers(std::move(buffers))
    {
    }

    id<MTLDevice> getDevice() const { return _device; }
    id<MTLCommandBuffer> getCommandBuffer() const { return _commandBuffer; }
    /** Encodes into the pass of the surrounding commands. Do not end it. nil when nothing can be drawn at the moment. */
    id<MTLRenderCommandEncoder> getEncoder() const { return _encoder; }
    /** The i-th texture or buffer passed to NativeRenderCommand::init, nil if it was destroyed. */
    id<MTLTexture> getTexture(std::size_t index) const { return index < _textures.size() ? _textures[index] : nil; }
    id<MTLBuffer> getBuffer(std::size_t index) const { return index < _buffers.size() ? _buffers[index] : nil; }

private:
    id<MTLDevice> _device;
    id<MTLCommandBuffer> _commandBuffer;
    id<MTLRenderCommandEncoder> _encoder;
    std::vector<id<MTLTexture>> _textures;
    std::vector<id<MTLBuffer>> _buffers;
};

CC_BACKEND_END
