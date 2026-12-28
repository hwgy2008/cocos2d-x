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

#include "Macros.h"

#include <cstddef>

CC_BACKEND_BEGIN

/**
 * What NativeRenderCommand receives on the thread that owns the graphics context. Valid during the call only.
 * OpenGL code uses the methods below. On Metal, cast to NativeRenderContextMTL for the encoder and textures.
 */
class NativeRenderContext
{
public:
    virtual ~NativeRenderContext() = default;
    /** OpenGL name of the i-th texture or buffer passed to NativeRenderCommand::init, 0 if it was destroyed. */
    virtual unsigned int getGLTexture(std::size_t) const { return 0; }
    virtual unsigned int getGLBuffer(std::size_t) const { return 0; }
    /** OpenGL name of the framebuffer the surrounding commands draw to. */
    virtual unsigned int getGLFramebuffer() const { return 0; }
};

CC_BACKEND_END
