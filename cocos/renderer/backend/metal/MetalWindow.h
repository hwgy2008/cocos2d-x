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

#include "renderer/backend/SurfaceHost.h"

#include <atomic>
#include <cstdint>

#import <QuartzCore/CAMetalLayer.h>

CC_BACKEND_BEGIN

/** The layer the view shows. Metal has no context that belongs to a thread, so there is nothing to attach or detach. */
class MetalWindow final : public SurfaceHost
{
public:
    static MetalWindow& getInstance();

    /** Call before the device is created. The layer needs a device and is retained. */
    void setLayer(CAMetalLayer* layer);
    CAMetalLayer* getLayer() const { return _layer; }

    /** In pixels, from any thread. The layer is resized when the executor asks for the next drawable. */
    void setDrawableSize(uint32_t width, uint32_t height) { _requestedSize = (uint64_t(width) << 32) | height; }
    void applyDrawableSize();

    bool attachToThread() override { return true; }
    void detachFromThread() override {}
    bool present() override { return true; } // the executor shows the drawable with its command buffer

private:
    CAMetalLayer* _layer = nil;
    std::atomic<uint64_t> _requestedSize{0}; ///< 0 when nothing changed.
};

CC_BACKEND_END
