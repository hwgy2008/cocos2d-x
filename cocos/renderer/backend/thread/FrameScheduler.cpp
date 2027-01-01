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

#include "FrameScheduler.h"

#include "base/CCConsole.h"
#include "base/ccMacros.h"

#include <chrono>

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
#include <sys/resource.h>
#endif

CC_BACKEND_BEGIN

namespace {

constexpr std::size_t THREAD_STACK_SIZE = 1024 * 1024; // GPU drivers compile shaders on this stack.
constexpr auto STALL_REPORT_INTERVAL = std::chrono::seconds(5);
constexpr auto LONG_WAIT = std::chrono::milliseconds(20);

/** Holds a mutex a condition variable can wait with. std::unique_lock is not annotated for the analysis of Clang. */
class CC_SCOPED_LOCK WaitableLock
{
public:
    explicit WaitableLock(std::mutex& mutex) CC_ACQUIRES(mutex)
    : _lock(mutex)
    {
    }
    ~WaitableLock() CC_RELEASES() {}
    operator std::unique_lock<std::mutex>&() { return _lock; }

private:
    std::unique_lock<std::mutex> _lock;
};

struct ThreadStart
{
    std::function<void()> body;
};

void runThread(void* argument)
{
    std::unique_ptr<ThreadStart> start(static_cast<ThreadStart*>(argument));
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    setpriority(PRIO_PROCESS, 0, -4); // THREAD_PRIORITY_DISPLAY: the main thread waits for this one.
    pthread_setname_np(pthread_self(), "cocos-render");
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_setname_np("cocos-render");
#endif
    start->body();
}

} // namespace

bool NativeThread::start(std::function<void()> body)
{
    auto argument = std::make_unique<ThreadStart>(ThreadStart{std::move(body)});
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    auto entry = [](void* p) -> unsigned { runThread(p); return 0; };
    _handle = _beginthreadex(nullptr, static_cast<unsigned>(THREAD_STACK_SIZE), entry, argument.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!_handle)
        return false;
    _isRunning = true;
#else
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, THREAD_STACK_SIZE);
    pthread_t thread;
    const int error = pthread_create(&thread, &attributes, [](void* p) -> void* { runThread(p); return nullptr; }, argument.get());
    pthread_attr_destroy(&attributes);
    if (error)
        return false;
    _handle = thread;
    _isRunning = true;
#endif
    argument.release(); // The new thread owns it now.
    return true;
}

void NativeThread::join()
{
    if (!_isRunning)
        return;
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    WaitForSingleObject(reinterpret_cast<HANDLE>(_handle), INFINITE);
    CloseHandle(reinterpret_cast<HANDLE>(_handle));
#else
    pthread_join(_handle, nullptr);
#endif
    _handle = {};
    _isRunning = false;
}

FrameScheduler::FrameScheduler()
: _executor(createRenderExecutor(_reports))
{
    adoptMainThread();
    _recording = obtainPacket();
    // Out of memory: what the executor still works on is the only memory that can become free.
    _pool.setReclaimer([this] {
        if (!_inFlight.empty() && !_suspended)
            waitCompleted(_inFlight.back()->serial);
        reclaim();
    });
}

FrameScheduler::~FrameScheduler()
{
    stopThread();
    executeInline([this] { _executor.reset(); }); // Destroys what is left with the graphics context.
}

void FrameScheduler::adoptMainThread()
{
    _mainThread = std::this_thread::get_id();
    _performanceHint.enter(PerformanceHint::MAIN_THREAD);
}

std::unique_ptr<FramePacket> FrameScheduler::obtainPacket()
{
    std::unique_ptr<FramePacket> packet;
    if (_free.empty())
    {
        packet = std::make_unique<FramePacket>(_pool, _uploadBytes);
    }
    else
    {
        packet = std::move(_free.back());
        _free.pop_back();
    }
    packet->serial = _nextSerial++;
    return packet;
}

void FrameScheduler::setSurface(SurfaceHost* surface)
{
    CCASSERT(!isThreaded(), "the render thread already draws into another window");
    _surface = surface;
    _executor->setSurface(surface);
    if (_surface && _surface->sharesMainThread())
        _surface->detachFromThread();
}

/** Waits for the executor's thread. The condition is evaluated under the lock. */
template <typename Condition>
void FrameScheduler::waitUntil(Condition condition)
{
    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    auto nextReport = begin + STALL_REPORT_INTERVAL;
    for (;;)
    {
        {
            WaitableLock lock(_mutex);
            if (_workDone.wait_for(lock, LONG_WAIT, condition))
                return;
        }
        // That thread may be waiting for this one inside of the system.
        if (_surface)
            _surface->onLongWait();
        if (Clock::now() < nextReport)
            continue;
        nextReport += STALL_REPORT_INTERVAL;
        cocos2d::log("cocos2d: waited %d s for the render thread, the last packet it finished is %llu", static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - begin).count()),
            static_cast<unsigned long long>(_completed.load(std::memory_order_relaxed)));
    }
}

bool FrameScheduler::startThread()
{
    CCASSERT(_surface && !isThreaded(), "the render thread needs a window and runs only once");
    flush();
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _quit = false;
        _paused = false;
        _startResult = StartResult::PENDING;
    }
    if (!_surface->sharesMainThread())
        _surface->detachFromThread();

    const bool created = _thread.start([this] { threadMain(); });
    if (created)
    {
        waitUntil([this]() CC_REQUIRES(_mutex) { return _startResult != StartResult::PENDING; });
        std::lock_guard<std::mutex> lock(_mutex);
        if (_startResult == StartResult::READY)
            return true;
    }
    _thread.join();
    cocos2d::log("cocos2d: rendering stays on the main thread: %s", created ? "the graphics context cannot be used on another thread" : "the render thread could not be created");
    if (!_surface->sharesMainThread())
        _surface->attachToThread();
    return false;
}

void FrameScheduler::stopThread()
{
    if (!isThreaded())
        return;
    resume();
    waitIdle();
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _quit = true;
    }
    _workAvailable.notify_one();
    _thread.join();
    _performanceHint.leave(PerformanceHint::RENDER_THREAD);
    if (!_surface->sharesMainThread())
        _surface->attachToThread();
}

bool FrameScheduler::setMaxFramesAhead(int frames)
{
    if (frames != 0 && frames != 1)
        return false;
    _maxFramesAhead = frames;
    return true;
}

void FrameScheduler::threadMain()
{
    const bool attached = _surface->attachToThread();
    if (attached)
        _performanceHint.enter(PerformanceHint::RENDER_THREAD); // The main thread waits for the result of the start.
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _startResult = attached ? StartResult::READY : StartResult::FAILED;
    }
    _workDone.notify_one();
    if (!attached)
        return;

    std::vector<FramePacket*> work;
    for (;;)
    {
        const std::function<void()>* task = nullptr;
        {
            WaitableLock lock(_mutex);
            _workAvailable.wait(lock, [this]() CC_REQUIRES(_mutex) { return _quit || _task || (!_queue.empty() && !_paused); });
            task = _task;
            if (!task)
            {
                if (_queue.empty())
                    break;
                work.swap(_queue);
            }
        }
        if (task)
        {
            (*task)();
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _task = nullptr;
            }
            _workDone.notify_one();
            continue;
        }
        for (auto packet : work)
        {
            const auto serial = packet->serial;
            _executor->execute(*packet);
            // From here on the main thread may recycle the packet.
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _completed.store(serial, std::memory_order_release);
            }
            _workDone.notify_one();
        }
        work.clear();
    }
    _surface->detachFromThread();
}

bool FrameScheduler::canExecute() const
{
    return !_suspended && (isThreaded() || (_surface && _surface->sharesMainThread()) || _executor->canExecute());
}

void FrameScheduler::executeInline(const std::function<void()>& work)
{
    const bool attaches = _surface && _surface->sharesMainThread() && _inlineDepth == 0;
    ++_inlineDepth;
    if (attaches)
        _surface->attachToThread();
    work();
    if (attaches)
        _surface->detachFromThread();
    --_inlineDepth;
}

void FrameScheduler::submit(bool endOfFrame)
{
    // Without a thread the packet would be executed here. The recording just goes on when that is impossible: iOS ends an
    // app that uses the GPU in the background, and Android has no graphics context there.
    if (!isThreaded() && !canExecute())
        return;

    if (!_recording->isEmpty())
    {
        auto packet = std::move(_recording);
        _recording = obtainPacket();
        if (isThreaded())
        {
            auto raw = packet.get();
            _inFlight.push_back(std::move(packet));
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _queue.push_back(raw);
            }
            _workAvailable.notify_one();
        }
        else
        {
            // The game shares this thread and the graphics context, and may have changed any state since the last time.
            executeInline([this, &packet] {
                if (!packet->onlyPresents())
                    _executor->forgetState();
                _executor->execute(*packet);
            });
            _completed.store(packet->serial, std::memory_order_release);
            _inFlight.push_back(std::move(packet));
        }
    }
    if (endOfFrame && isThreaded() && !_inFlight.empty())
        _frameEnds.push_back(_inFlight.back()->serial);
    reclaim();
}

void FrameScheduler::reclaim()
{
    const auto completed = _completed.load(std::memory_order_acquire);
    while (!_inFlight.empty() && _inFlight.front()->serial <= completed)
    {
        // Detach before recycling: destroying a user closure can record, flush and get back here.
        auto packet = std::move(_inFlight.front());
        _inFlight.pop_front();
        packet->recycle(_dueReadbacks);
        _free.push_back(std::move(packet));
    }
}

void FrameScheduler::waitCompleted(uint64_t serial)
{
    if (_completed.load(std::memory_order_acquire) >= serial)
        return;
    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    waitUntil([this, serial] { return _completed.load(std::memory_order_relaxed) >= serial; });
    _waitMicroseconds += std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count();
}

void FrameScheduler::enforceUploadBudget()
{
    // While suspended nothing is consumed, so waiting would never end; keep collecting instead.
    if (bytesInFlight() <= UPLOAD_BUDGET || !canExecute())
        return;
    flush();
    while (bytesInFlight() > UPLOAD_BUDGET && !_inFlight.empty())
    {
        ++_synchronousWaits;
        waitCompleted(_inFlight.front()->serial);
        reclaim();
    }
}

void FrameScheduler::beginFrame()
{
    if (!_suspended)
    {
        while (_frameEnds.size() > static_cast<std::size_t>(_maxFramesAhead))
        {
            waitCompleted(_frameEnds.front());
            _frameEnds.pop_front();
        }
    }
    reclaim();
    _pool.endFrame();
    deliverReadbacks();
    collectReports();
}

void FrameScheduler::deliverReadbacks()
{
    auto readbacks = std::move(_dueReadbacks);
    _dueReadbacks.clear();
    for (const auto& readback : readbacks)
        if (readback->callback)
            readback->callback(readback->pixels, readback->width, readback->height);
}

void FrameScheduler::finishReadbacks()
{
    waitIdle();
    reclaim();
    deliverReadbacks();
}

void FrameScheduler::collectReports()
{
    std::vector<std::string> errors;
    bool contextLost = false;
    if (!_reports.take(errors, contextLost))
        return;
    for (const auto& error : errors)
        cocos2d::log("cocos2d: render error: %s", error.c_str());
    _contextLost |= contextLost;
}

void FrameScheduler::checkContext()
{
    if (!_surface)
        return;
    runOnExecutor([this] {
        if (!_surface->ensureContext())
            _executor->onContextLost();
        else
            _executor->checkDevice();
    });
}

bool FrameScheduler::takeContextLoss()
{
    collectReports();
    const bool contextLost = _contextLost;
    _contextLost = false;
    return contextLost;
}

void FrameScheduler::endFrame()
{
    submit(true);
}

void FrameScheduler::flush()
{
    submit(false);
}

void FrameScheduler::flushIfInline()
{
    if (!isThreaded())
        flush();
}

void FrameScheduler::runNativeCallback(const std::function<void()>& callback)
{
    if (isThreaded())
    {
        callback();
        return;
    }
    flush();
    executeInline(callback);
}

bool FrameScheduler::waitFor(uint64_t serial)
{
    if (serial >= _recording->serial)
        flush();
    if (_completed.load(std::memory_order_acquire) >= serial)
        return true;
    // An empty packet is not submitted and keeps its serial, so there may be nothing to wait for.
    if (_inFlight.empty())
        return _recording->isEmpty();
    if (_suspended)
        return false;
    ++_synchronousWaits;
    waitCompleted(std::min(serial, _inFlight.back()->serial));
    reclaim();
    return true;
}

void FrameScheduler::runOnExecutor(const std::function<void()>& task)
{
    waitIdle();
    if (!isThreaded())
    {
        executeInline(task);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _task = &task;
    }
    _workAvailable.notify_one();
    waitUntil([this]() CC_REQUIRES(_mutex) { return !_task; });
}

void FrameScheduler::suspend()
{
    if (_suspended)
        return;
    runOnExecutor([this] { _executor->finishBeforeSuspend(); });
    if (isThreaded())
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _paused = true; // The queue is empty now, so nothing is being executed.
    }
    _suspended = true;
    trimMemory();
}

void FrameScheduler::resume()
{
    if (!_suspended)
        return;
    _suspended = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _paused = false;
    }
    _workAvailable.notify_one();
}

FrameScheduler::Stats FrameScheduler::stats() const
{
    return {_waitMicroseconds, _synchronousWaits, _pool.allocatedBytes(), _uploadBytes.load(std::memory_order_relaxed)};
}

CC_BACKEND_END
