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

#include "PerformanceHint.h"

#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
#include <dlfcn.h>
#include <pthread.h>

#include <algorithm>
#include <cmath>
#endif

CC_BACKEND_BEGIN

#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID

namespace {

/** The functions of Android 13. The engine also runs on older versions, so it cannot be linked with them. */
struct System
{
    APerformanceHintManager* manager = nullptr; ///< nullptr if the system cannot do this.
    APerformanceHintSession* (*createSession)(APerformanceHintManager*, const int32_t*, size_t, int64_t) = nullptr;
    int (*updateTarget)(APerformanceHintSession*, int64_t) = nullptr;
    int (*reportDuration)(APerformanceHintSession*, int64_t) = nullptr;
    void (*closeSession)(APerformanceHintSession*) = nullptr;

    System()
    {
        const auto library = dlopen("libandroid.so", RTLD_NOW);
        if (!library)
            return;
        const auto load = [library](auto& function, const char* name) {
            const auto address = dlsym(library, name);
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(address);
            return address != nullptr;
        };
        APerformanceHintManager* (*getManager)() = nullptr;
        if (load(getManager, "APerformanceHint_getManager") && load(createSession, "APerformanceHint_createSession")
            && load(updateTarget, "APerformanceHint_updateTargetWorkDuration") && load(reportDuration, "APerformanceHint_reportActualWorkDuration")
            && load(closeSession, "APerformanceHint_closeSession"))
            manager = getManager();
    }
};

const System& system()
{
    static const System instance;
    return instance;
}

/** How long a thread has worked so far, in nanoseconds. Waiting does not count, not even for the display. */
int64_t workedTime(clockid_t clock)
{
    timespec time = {};
    clock_gettime(clock, &time);
    return time.tv_sec * int64_t(1000000000) + time.tv_nsec;
}

} // namespace

PerformanceHint::~PerformanceHint()
{
    setEnabled(false);
}

bool PerformanceHint::setEnabled(bool enabled)
{
    if (enabled == _isEnabled)
        return true;
    _isEnabled = enabled && system().manager;
    for (auto& worker : _workers)
        if (_isEnabled && worker.thread)
            _isEnabled = open(worker);
    if (!_isEnabled)
        for (auto& worker : _workers)
            close(worker);
    return _isEnabled == enabled;
}

void PerformanceHint::enter(Role role)
{
    auto& worker = _workers[role];
    close(worker);
    worker.thread = pthread_gettid_np(pthread_self());
    pthread_getcpuclockid(pthread_self(), &worker.clock);
    if (_isEnabled)
        open(worker);
}

void PerformanceHint::leave(Role role)
{
    close(_workers[role]);
    _workers[role] = {};
}

void PerformanceHint::reportFrame(float seconds)
{
    if (!_isEnabled)
        return;
    const auto target = std::llround(seconds * 1e9);
    const bool hasNewTarget = target > 0 && target != _target;
    if (hasNewTarget)
        _target = target;
    for (auto& worker : _workers)
    {
        if (!worker.session)
            continue;
        if (hasNewTarget)
            system().updateTarget(worker.session, _target);
        const auto time = workedTime(worker.clock);
        system().reportDuration(worker.session, std::max<int64_t>(time - worker.reportedTime, 1)); // 0 is not allowed.
        worker.reportedTime = time;
    }
}

bool PerformanceHint::open(Worker& worker)
{
    worker.session = system().createSession(system().manager, &worker.thread, 1, _target);
    worker.reportedTime = workedTime(worker.clock);
    return worker.session != nullptr;
}

void PerformanceHint::close(Worker& worker)
{
    if (worker.session)
        system().closeSession(worker.session);
    worker.session = nullptr;
}

#else

PerformanceHint::~PerformanceHint() {}

bool PerformanceHint::setEnabled(bool enabled)
{
    return !enabled;
}

void PerformanceHint::enter(Role) {}

void PerformanceHint::leave(Role) {}

void PerformanceHint::reportFrame(float) {}

#endif

CC_BACKEND_END
