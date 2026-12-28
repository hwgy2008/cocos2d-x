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

#include "VKLoader.h"
#include "renderer/backend/DeviceInfo.h"
#include "renderer/backend/SurfaceHost.h"
#include "renderer/backend/executor/RenderExecutor.h"

#include <atomic>
#include <memory>

CC_BACKEND_BEGIN

/** What the device can do beyond what the engine requires. */
struct VKFeatures
{
    bool wideLines = false;
    bool bresenhamLines = false; ///< Lines that cover the same pixels as in OpenGL.
    bool depthClipControl = false; ///< Converts depth from -1 to 1 the same way as OpenGL. Otherwise the vertex shader does.
    bool textureCompressionBC = false;
    bool textureCompressionETC2 = false;
    bool textureCompressionASTC = false;
};

/**
 * The Vulkan device. Created on the main thread before the first window, because a window that shows Vulkan is another
 * one than a window for OpenGL. Afterwards only the executor uses it.
 */
class VKContext
{
public:
    /** Returns nullptr and the reason if this machine cannot use Vulkan. */
    static std::shared_ptr<VKContext> create(std::string& problem);
    /**
     * The context that executors are created for, nullptr if the engine uses another API. Set by the platform code when
     * it has a window for it.
     */
    static const std::shared_ptr<VKContext>& active();
    static void setActive(std::shared_ptr<VKContext> context);

    ~VKContext();
    VKContext(const VKContext&) = delete;
    VKContext& operator=(const VKContext&) = delete;

    /** Whether frames can be shown in this window, a HWND or an ANativeWindow*. Otherwise gives the reason. */
    bool supportsWindow(void* window, std::string& problem);
    VkSurfaceKHR createSurface(void* window, std::string& problem);
    /** After the device was lost and all of its objects were destroyed. */
    bool recreateDevice(std::string& problem);

    /** Whether images of this format can be used in all of these ways. */
    bool supportsFormat(VkFormat format, VkFormatFeatureFlags features) const;
    bool supportsVertexFormat(VkFormat format) const;
    /** The index of a memory type with these properties, -1 if there is none among `allowedTypes`. */
    int findMemoryType(uint32_t allowedTypes, VkMemoryPropertyFlags properties) const;

    const VKFunctions& vk() const { return _vk; }
    VkInstance instance() const { return _instance; }
    VkDevice device() const { return _device; }
    VkQueue queue() const { return _queue; }
    uint32_t queueFamily() const { return _queueFamily; }
    VkPhysicalDevice physicalDevice() const { return _physicalDevice; }
    const VkPhysicalDeviceProperties& properties() const { return _properties; }
    const VkPhysicalDeviceMemoryProperties& memoryProperties() const { return _memoryProperties; }
    const VKFeatures& features() const { return _features; }
    VkFormat depthStencilFormat() const { return _depthStencilFormat; }
    const DeviceCaps& caps() const { return _caps; }

    // ---- for tests

    struct TestOptions
    {
        bool allowsSoftware = false; ///< Accept a device that is a program for the CPU.
        /** Runs after functions were loaded, for example to put a checker in between. */
        void (*intercept)(VKFunctions& vk) = nullptr;
        /** Creating fails at this step, counted from 1, as if the machine did not support it. */
        int failingStep = 0;
        /** Buffers go to memory the CPU can read quickly, for a checker that looks at them. */
        bool usesReadableMemory = false;
        /**
         * Draws the window the way OpenGL does, with the first row at the bottom, into an image that is not shown. Tells
         * differences that come from the direction from all others.
         */
        bool drawsUpright = false;
        /** Behaves like a device without optional formats and features. */
        bool isMinimal = false;
    };
    static TestOptions& testOptions();

private:
    VKContext() = default;
    bool createInstance(std::string& problem);
    bool choosePhysicalDevice(std::string& problem);
    bool createDevice(std::string& problem);
    bool isUsable(VkPhysicalDevice device, uint32_t& queueFamily, std::string& problem) const;
    void describe();
    bool passes(int step, std::string& problem) const;

    VKFunctions _vk;
    VkInstance _instance = VK_NULL_HANDLE;
    VkPhysicalDevice _physicalDevice = VK_NULL_HANDLE;
    VkDevice _device = VK_NULL_HANDLE;
    VkQueue _queue = VK_NULL_HANDLE;
    uint32_t _queueFamily = 0;
    VkPhysicalDeviceProperties _properties{};
    VkPhysicalDeviceMemoryProperties _memoryProperties{};
    VKFeatures _features;
    VkFormat _depthStencilFormat = VK_FORMAT_UNDEFINED;
    DeviceCaps _caps;
};

/** The window as the scheduler sees it. Vulkan has nothing that belongs to a thread, so there is little to do. */
class VKWindow : public SurfaceHost
{
public:
    /** @param sampleCount For smooth edges, 0 or 1 for none. */
    explicit VKWindow(void* window = nullptr, int sampleCount = 0)
    : _window(window)
    , _sampleCount(sampleCount)
    {
    }

    bool attachToThread() override { return true; }
    void detachFromThread() override {}
    bool present() override { return true; } // The executor does it.

    /** nullptr while there is none. Change it only while the executor does not use it, see RenderExecutor::releaseWindow(). */
    void* window() const { return _window; }
    void setWindow(void* window) { _window = window; }
    int sampleCount() const { return _sampleCount; }
    void setSampleCount(int count) { _sampleCount = count; }
    /** How many refreshes of the display a frame stays: 1 waits for the display, 0 does not. Works on any thread. */
    int swapInterval() const { return _swapInterval.load(std::memory_order_relaxed); }
    void setSwapInterval(int interval) { _swapInterval.store(interval, std::memory_order_relaxed); }

private:
    void* _window;
    int _sampleCount;
    std::atomic<int> _swapInterval{1};
};

CC_BACKEND_END
