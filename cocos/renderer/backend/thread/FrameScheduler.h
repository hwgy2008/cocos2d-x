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

#include "renderer/backend/executor/RenderExecutor.h"
#include "renderer/backend/thread/PerformanceHint.h"

#include <condition_variable>
#include <deque>
#include <thread>
#if CC_TARGET_PLATFORM != CC_PLATFORM_WIN32
#include <pthread.h>
#endif

CC_BACKEND_BEGIN

/** Runs the executor on its own thread. std::thread cannot set the stack size and priority this needs. */
class NativeThread
{
public:
    ~NativeThread() { join(); }
    bool start(std::function<void()> body);
    void join();
    bool isRunning() const { return _isRunning; }

private:
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    uintptr_t _handle = 0;
#else
    pthread_t _handle = {};
#endif
    bool _isRunning = false;
};

/**
 * Moves packets from the main thread to the executor and back, and decides who waits for whom.
 *
 * All members are called on the main thread. The executor's thread never waits for the main thread, so the
 * only wait direction is main -> executor -> GPU and no cycle can form. Without a thread, submitting runs the
 * executor in place; everything else is identical, which is what keeps both modes equivalent.
 */
class FrameScheduler
{
public:
    /** Upload memory that may be waiting for the executor before the main thread has to wait. */
    static constexpr std::size_t UPLOAD_BUDGET = 64 * 1024 * 1024;

    FrameScheduler();
    ~FrameScheduler();

    RenderExecutor& executor() { return *_executor; }

    // ---- mode

    /** Sets the window everything is shown in, nullptr if the view shows the frames itself. */
    void setSurface(SurfaceHost* surface);
    /** Hands the graphics context to a new thread. On failure everything keeps running on this thread. */
    bool startThread();
    /** Executes everything recorded, joins the thread and takes the graphics context back. */
    void stopThread();
    bool isThreaded() const { return _thread.isRunning(); }
    bool setMaxFramesAhead(int frames);
    bool isMainThread() const { return std::this_thread::get_id() == _mainThread; }
    /** From now on the calling thread is the main thread. The previous one must have stopped using the engine. */
    void adoptMainThread();
    PerformanceHint& performanceHint() { return _performanceHint; }

    // ---- recording

    FramePacket& packet() { return *_recording; }
    /** Changes whenever packet() starts to be a different one, so data recorded into it can be reused until then. */
    uint64_t recordingSerial() const { return _recording->serial; }
    /** Call after recording data to upload; waits while more than UPLOAD_BUDGET is recorded or in flight. */
    void enforceUploadBudget();

    // ---- frame flow

    /** Waits until the executor is close enough behind, then delivers readback results and reports. */
    void beginFrame();
    void endFrame();
    /** Submits what is recorded without ending the frame. */
    void flush();
    /** Runs everything recorded so far now if there is no thread; otherwise does nothing. */
    void flushIfInline();
    /**
     * Runs a callback of the game. Without a thread it may use the graphics API, so everything recorded before it is
     * executed first.
     */
    void runNativeCallback(const std::function<void()>& callback);
    /**
     * Returns once the packet with this serial has been executed, submitting it first if necessary. False means that it
     * was not, because the executor is suspended.
     */
    bool waitFor(uint64_t serial);
    bool waitIdle() { return waitFor(_recording->serial); }
    /** Calls back everyone who waits for pixels that were asked for so far. */
    void finishReadbacks();

    // ---- app lifecycle

    /** After this returns the executor issues no work until resume(). Recording stays possible. */
    void suspend();
    void resume();
    bool isSuspended() const { return _suspended; }
    /** Finds out whether the graphics context was lost while nothing was shown. takeContextLoss() tells the result. */
    void checkContext();
    /**
     * Whether the graphics context was replaced since the last call. Everything the device created is gone then, and the
     * caller has to restore it.
     */
    bool takeContextLoss();
    /** Runs the task where the graphics context is current, after everything recorded so far, and waits for it. */
    void runOnExecutor(const std::function<void()>& task);
    /** Frees the memory of packets that is not in use. Call when the app is not going to draw for a while. */
    void trimMemory() { _pool.freeIdleChunks(); }

    // ---- statistics

    struct Stats
    {
        uint64_t mainThreadWaitMicroseconds = 0; ///< Total time beginFrame, waitFor and the budget blocked.
        uint64_t synchronousWaits = 0;           ///< Waits outside beginFrame.
        std::size_t packetBytes = 0;             ///< Memory held for packets, idle chunks included.
        std::size_t uploadBytesInFlight = 0;
    };
    Stats stats() const;

private:
    void submit(bool endOfFrame);
    void reclaim();
    void waitCompleted(uint64_t serial);
    template <typename Condition>
    void waitUntil(Condition condition);
    std::size_t bytesInFlight() const { return _uploadBytes.load(std::memory_order_relaxed) + _pool.usedBytes(); }
    void threadMain();
    /** Whether work can be executed now, or has to wait for the app to come back. */
    bool canExecute() const;
    void executeInline(const std::function<void()>& work);
    std::unique_ptr<FramePacket> obtainPacket();
    void deliverReadbacks();
    void collectReports();

    std::thread::id _mainThread;
    PerformanceHint _performanceHint;
    ExecutorReports _reports;
    std::unique_ptr<RenderExecutor> _executor;

    ChunkPool _pool;
    std::atomic<std::size_t> _uploadBytes{0};
    uint64_t _nextSerial = 1;
    std::unique_ptr<FramePacket> _recording;
    std::vector<std::unique_ptr<FramePacket>> _free;
    std::deque<std::unique_ptr<FramePacket>> _inFlight; ///< Submission order. The executor only uses raw pointers.
    std::deque<uint64_t> _frameEnds;                    ///< Last serial of each frame that may still be executing.
    std::vector<std::shared_ptr<ReadbackResult>> _dueReadbacks;
    int _maxFramesAhead = 1;
    bool _suspended = false;
    bool _contextLost = false;
    int _inlineDepth = 0;
    SurfaceHost* _surface = nullptr;
    uint64_t _waitMicroseconds = 0;
    uint64_t _synchronousWaits = 0;

    // Shared with the executor's thread. The counters written by different threads get their own cache lines.
    static constexpr std::size_t CACHE_LINE = 128;
    alignas(CACHE_LINE) std::atomic<uint64_t> _completed{0};
    alignas(CACHE_LINE) std::mutex _mutex;
    std::condition_variable _workAvailable;
    std::condition_variable _workDone;
    std::vector<FramePacket*> _queue CC_GUARDED_BY(_mutex);
    const std::function<void()>* _task CC_GUARDED_BY(_mutex) = nullptr; ///< Set by runOnExecutor until the task has run.
    bool _paused CC_GUARDED_BY(_mutex) = false;
    bool _quit CC_GUARDED_BY(_mutex) = false;
    enum class StartResult
    {
        PENDING,
        READY,
        FAILED
    };
    StartResult _startResult CC_GUARDED_BY(_mutex) = StartResult::PENDING;
    NativeThread _thread;
};

CC_BACKEND_END
