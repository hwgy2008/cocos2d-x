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

#include "renderer/backend/Types.h"

CC_BACKEND_BEGIN

/**
 * How a texture is sampled after a change. OpenGL ES 2 cannot repeat textures whose size is not a power of two and has no
 * mipmaps for them. Every backend keeps to that, so a game looks the same everywhere.
 */
inline SamplerDescriptor resolveSampler(const SamplerDescriptor& current, const SamplerDescriptor& change, bool hasMipmaps, bool isPowerOfTwo)
{
    SamplerDescriptor result = current;
    if (change.magFilter != SamplerFilter::DONT_CARE)
        result.magFilter = change.magFilter == SamplerFilter::NEAREST ? SamplerFilter::NEAREST : SamplerFilter::LINEAR;
    if (change.minFilter != SamplerFilter::DONT_CARE)
        result.minFilter = !hasMipmaps || isPowerOfTwo ? change.minFilter : change.minFilter == SamplerFilter::LINEAR ? SamplerFilter::LINEAR : SamplerFilter::NEAREST;
    const auto resolveAddress = [isPowerOfTwo](SamplerAddressMode& mode, SamplerAddressMode wanted) {
        if (wanted != SamplerAddressMode::DONT_CARE)
            mode = isPowerOfTwo ? wanted : SamplerAddressMode::CLAMP_TO_EDGE;
    };
    resolveAddress(result.sAddressMode, change.sAddressMode);
    resolveAddress(result.tAddressMode, change.tAddressMode);
    return result;
}

CC_BACKEND_END
