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

#include "VKContext.h"

CC_BACKEND_BEGIN

/**
 * Records and submits work in the order the GPU executes it. A submission has two parts: uploads first, then drawing.
 * Something new can be uploaded while a render pass is recorded, as long as the drawing part did not use the old content.
 */
class VKFrames
{
public:
    /** More would only add latency: the main thread is one frame ahead already. */
    static constexpr uint32_t MAX_IN_FLIGHT = 2;

    explicit VKFrames(VKContext& context)
    : _context(context)
    {
    }
    ~VKFrames() { destroy(); }

    bool create();
    void destroy();

    /** The number of the submission that is being recorded. Grows by one with every submit(). */
    uint64_t serial() const { return _serial; }
    /** Everything up to this one is finished. */
    uint64_t completed() const { return _completed; }

    // Each begins the submission if nothing was recorded yet, which waits while MAX_IN_FLIGHT are not finished.
    VkCommandBuffer uploads();
    VkCommandBuffer draws();
    /** Signaled when an image of the window can be drawn to. */
    VkSemaphore windowReady();

    bool isEmpty() const { return !current().hasBegun; }
    /** Different whenever draws() is another command buffer, whose state is unknown. */
    uint64_t drawsId() const { return _serial; }

    /** @param waitsForWindow Whether windowReady() was used. @param drawn Signaled when the work is done, or VK_NULL_HANDLE. */
    VkResult submit(bool waitsForWindow, VkSemaphore drawn);
    /** Forgets what was recorded and not submitted. Nothing may be executed any more. */
    void abandon();
    /** Waits for everything that was submitted. */
    VkResult waitIdle();
    /** The first error that has no other way to be reported, for example of waiting. */
    VkResult error() const { return _error; }

private:
    struct Submission
    {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer uploads = VK_NULL_HANDLE, draws = VK_NULL_HANDLE;
        VkSemaphore windowReady = VK_NULL_HANDLE;
        VkFence done = VK_NULL_HANDLE;
        uint64_t serial = 0; ///< 0 if it is not waited for.
        bool hasBegun = false, hasUploads = false, hasDraws = false;
    };

    Submission& current() { return _submissions[_serial % MAX_IN_FLIGHT]; }
    const Submission& current() const { return _submissions[_serial % MAX_IN_FLIGHT]; }
    void begin();
    void begin(VkCommandBuffer buffer);
    void wait(Submission& submission);

    VKContext& _context;
    Submission _submissions[MAX_IN_FLIGHT];
    uint64_t _serial = 1;
    uint64_t _completed = 0;
    VkResult _error = VK_SUCCESS;
};

CC_BACKEND_END
