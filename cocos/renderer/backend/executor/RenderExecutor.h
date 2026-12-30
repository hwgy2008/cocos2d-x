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
#include "renderer/backend/stream/FramePacket.h"

#include <mutex>

CC_BACKEND_BEGIN

/** Facts about the graphics device, queried once while the executor is created and constant afterwards. */
struct DeviceCaps
{
    std::string vendor, renderer, version, extensions;
    int glesVersion = 0; ///< See DeviceInfo::getGLESVersion().
    int maxVertexAttributes = 0;
    int maxTextureSize = 0;
    int maxTextureUnits = 0;
    int maxSamples = 0;
    bool features[32] = {}; ///< Indexed by FeatureType.
};

/** Messages an executor has for the main thread. Written rarely, so one lock is enough. */
class ExecutorReports
{
public:
    void error(std::string message);
    void contextLost();
    /** Main thread. Returns false when there is nothing to handle. */
    bool take(std::vector<std::string>& errors, bool& contextLost);

private:
    static constexpr std::size_t MAX_PENDING_ERRORS = 64; ///< A broken draw repeats every frame; keep the first ones.
    std::atomic<bool> _pending{false};
    std::mutex _mutex;
    std::vector<std::string> _errors CC_GUARDED_BY(_mutex);
    bool _contextLost CC_GUARDED_BY(_mutex) = false;
};

/**
 * Turns packets into calls of one graphics API and owns every graphics object. An executor is used by one
 * thread at a time and must not touch nodes, Director or any other main thread state.
 */
class RenderExecutor
{
public:
    explicit RenderExecutor(ExecutorReports& reports)
    : _reports(reports)
    {
    }
    virtual ~RenderExecutor() = default;

    virtual const DeviceCaps& caps() const = 0;
    virtual void execute(FramePacket& packet) = 0;
    virtual void setSurface(SurfaceHost* surface) { _surface = surface; }
    /** Stops using the window of the surface. It can go away or be replaced when this returns. For executors that show frames themselves. */
    virtual void releaseWindow() {}
    /** The graphics state was changed by someone else; whatever is needed next has to be set again. */
    virtual void forgetState() {}
    /**
     * The graphics context was replaced by a new one. Forgets all objects and asks the main thread to create them again,
     * which it does under the same handles.
     */
    virtual void onContextLost() { _reports.contextLost(); }
    /** Finds out whether the device was lost while nothing was drawn, and then does the same. SurfaceHost::ensureContext() does it for OpenGL. */
    virtual void checkDevice() {}
    /** Whether the graphics API can be used on this thread now. */
    virtual bool canExecute() const { return true; }
    /** Finds out what a program consists of without creating it. Works in the background too. False if it cannot. */
    virtual bool inspectProgram(const ProgramSource& source, ProgramReflection& reflection) = 0;
    /** Returns once all submitted work no longer needs the app to be in the foreground. */
    virtual void finishBeforeSuspend() {}

protected:
    ExecutorReports& _reports;
    SurfaceHost* _surface = nullptr;
};

using RenderExecutorFactory = std::unique_ptr<RenderExecutor> (*)(ExecutorReports& reports);

/** Creates the executor for the current platform. A graphics context must be current on the calling thread. */
std::unique_ptr<RenderExecutor> createPlatformExecutor(ExecutorReports& reports);

/** Replaces the platform's executor for devices created from now on, nullptr restores it. */
void setRenderExecutorFactory(RenderExecutorFactory factory);
std::unique_ptr<RenderExecutor> createRenderExecutor(ExecutorReports& reports);

/** Maps handles to the executor's own resource type and rejects handles that were destroyed or never created. */
template <typename HandleType, typename Resource>
class ResourceTable
{
public:
    Resource* find(HandleType handle)
    {
        if (handle.index - 1 >= _last) // Also if it is 0, which no valid handle has.
            return nullptr;
        auto& slot = _slots[handle.index];
        return slot.occupied && slot.generation == handle.generation ? &slot.resource : nullptr;
    }

    Resource& create(HandleType handle)
    {
        if (handle.index >= _slots.size())
        {
            _slots.resize(handle.index + 1);
            _last = handle.index;
        }
        auto& slot = _slots[handle.index];
        slot.generation = handle.generation;
        slot.occupied = true;
        slot.resource = Resource{};
        return slot.resource;
    }

    void remove(HandleType handle)
    {
        if (!find(handle))
            return;
        _slots[handle.index].occupied = false;
        _slots[handle.index].resource = Resource{};
    }

    void clear()
    {
        _slots.clear();
        _last = 0;
    }

    template <typename Function>
    void forEach(Function&& function)
    {
        for (auto& slot : _slots)
            if (slot.occupied)
                function(slot.resource);
    }

private:
    struct Slot
    {
        uint32_t generation = 0;
        bool occupied = false;
        Resource resource{};
    };
    std::vector<Slot> _slots;
    uint32_t _last = 0; ///< The highest index. Every draw looks up several handles, and _slots.size() would divide each time.
};

CC_BACKEND_END
