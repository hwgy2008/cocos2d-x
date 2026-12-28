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

CC_BACKEND_BEGIN

/**
 * The window as the thread that owns the graphics context sees it. A GLView that returns one from
 * getSurfaceHost() allows rendering on a separate thread. All members are called on the owning thread.
 */
class SurfaceHost
{
public:
    virtual ~SurfaceHost() = default;
    /** Makes the graphics context usable on the calling thread. Returns false if that is impossible. */
    virtual bool attachToThread() = 0;
    virtual void detachFromThread() = 0;
    /**
     * True if the main thread has another graphics context that has to be current most of the time. Rendering on the main
     * thread attaches this one only while it executes then.
     */
    virtual bool sharesMainThread() const { return false; }
    /**
     * Shows the finished frame, for executors that do not do it themselves. May block until the display is ready. Returns
     * false when the graphics context was lost; a new and empty one is current then.
     */
    virtual bool present() = 0;
    /**
     * Checks the graphics context without showing anything, for example after the app was in the background. Returns false
     * when it was lost; a new and empty one is current then. The default is for windows that never lose it.
     */
    virtual bool ensureContext() { return true; }
    /**
     * Called on the main thread, and again and again, when it has waited for the owning thread for some time. Some systems
     * need the main thread to show something. Neither the engine nor the game may be used here.
     */
    virtual void onLongWait() {}
};

CC_BACKEND_END
