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

#include "renderer/backend/Macros.h"
#include "platform/CCPlatformConfig.h"

#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
#include <android/performance_hint.h>
#include <time.h>
#endif

CC_BACKEND_BEGIN

/**
 * Tells the system how long the threads work for a frame and how long a frame may take, so it can choose cores and clock
 * rates that are just fast enough. That is the performance hint API of Android 13 and newer. Nothing happens elsewhere.
 *
 * Every thread has a session of its own: the two work on different frames at the same time, so one can be late while the
 * other has time left. Disabled until setEnabled() is called.
 */
class PerformanceHint
{
public:
    enum Role { MAIN_THREAD, RENDER_THREAD, ROLE_COUNT };

    PerformanceHint() = default;
    ~PerformanceHint();
    PerformanceHint(const PerformanceHint&) = delete;
    PerformanceHint& operator=(const PerformanceHint&) = delete;

    /** @return False if the system cannot do this. It stays disabled then. */
    bool setEnabled(bool enabled);
    bool isEnabled() const { return _isEnabled; }

    /** From now on the calling thread is the one with this role. */
    void enter(Role role);
    /** The thread with this role has ended. */
    void leave(Role role);
    /** Call at the end of every frame. @param seconds How long a frame may take. */
    void reportFrame(float seconds);

private:
    bool _isEnabled = false;
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    struct Worker
    {
        int32_t thread = 0;
        clockid_t clock = 0;
        int64_t reportedTime = 0;
        APerformanceHintSession* session = nullptr;
    };

    bool open(Worker& worker);
    void close(Worker& worker);

    Worker _workers[ROLE_COUNT];
    int64_t _target = 1000000000 / 60; ///< In nanoseconds.
#endif
};

CC_BACKEND_END
