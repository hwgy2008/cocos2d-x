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
#include "VKFrames.h"

CC_BACKEND_BEGIN

bool VKFrames::create()
{
    const auto& vk = _context.vk();
    const auto device = _context.device();
    _error = VK_SUCCESS;
    for (auto& submission : _submissions)
    {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = _context.queueFamily();
        const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (created(vk.CreateCommandPool(device, &pool, nullptr, &submission.pool), submission.pool) != VK_SUCCESS || created(vk.CreateFence(device, &fence, nullptr, &submission.done), submission.done) != VK_SUCCESS
            || created(vk.CreateSemaphore(device, &semaphore, nullptr, &submission.windowReady), submission.windowReady) != VK_SUCCESS)
            return false;
        VkCommandBufferAllocateInfo buffers{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        buffers.commandPool = submission.pool;
        buffers.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        buffers.commandBufferCount = 2;
        VkCommandBuffer pair[2];
        if (vk.AllocateCommandBuffers(device, &buffers, pair) != VK_SUCCESS)
            return false;
        submission.uploads = pair[0];
        submission.draws = pair[1];
    }
    return true;
}

void VKFrames::destroy()
{
    const auto& vk = _context.vk();
    const auto device = _context.device();
    for (auto& submission : _submissions)
    {
        if (submission.pool)
            vk.DestroyCommandPool(device, submission.pool, nullptr);
        if (submission.done)
            vk.DestroyFence(device, submission.done, nullptr);
        if (submission.windowReady)
            vk.DestroySemaphore(device, submission.windowReady, nullptr);
        submission = Submission();
    }
    _completed = _serial;
    ++_serial;
}

void VKFrames::wait(Submission& submission)
{
    if (!submission.serial)
        return;
    // A GPU that hangs is reset by the system, which ends this with VK_ERROR_DEVICE_LOST.
    const auto result = _context.vk().WaitForFences(_context.device(), 1, &submission.done, VK_TRUE, UINT64_MAX);
    if (result != VK_SUCCESS && _error == VK_SUCCESS)
        _error = result;
    _completed = submission.serial > _completed ? submission.serial : _completed;
    submission.serial = 0;
}

void VKFrames::begin()
{
    auto& submission = current();
    if (submission.hasBegun)
        return;
    wait(submission);
    _context.vk().ResetFences(_context.device(), 1, &submission.done);
    _context.vk().ResetCommandPool(_context.device(), submission.pool, 0);
    submission.hasBegun = true;
    submission.hasUploads = submission.hasDraws = false;
}

void VKFrames::begin(VkCommandBuffer buffer)
{
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    const auto result = _context.vk().BeginCommandBuffer(buffer, &info);
    if (result != VK_SUCCESS && _error == VK_SUCCESS)
        _error = result;
}

VkCommandBuffer VKFrames::uploads()
{
    begin();
    auto& submission = current();
    if (!submission.hasUploads)
        begin(submission.uploads);
    submission.hasUploads = true;
    return submission.uploads;
}

VkCommandBuffer VKFrames::draws()
{
    begin();
    auto& submission = current();
    if (!submission.hasDraws)
        begin(submission.draws);
    submission.hasDraws = true;
    return submission.draws;
}

VkSemaphore VKFrames::windowReady()
{
    begin();
    return current().windowReady;
}

VkResult VKFrames::submit(bool waitsForWindow, VkSemaphore drawn)
{
    auto& submission = current();
    if (!submission.hasBegun)
        return VK_SUCCESS;
    const auto& vk = _context.vk();
    VkCommandBuffer buffers[2];
    uint32_t count = 0;
    auto result = _error;
    for (const auto& [isUsed, buffer] : {std::pair(submission.hasUploads, submission.uploads), std::pair(submission.hasDraws, submission.draws)})
    {
        if (!isUsed)
            continue;
        const auto ended = vk.EndCommandBuffer(buffer);
        result = result == VK_SUCCESS ? ended : result;
        buffers[count++] = buffer;
    }

    // Drawing to the window waits for it, everything before that does not.
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.waitSemaphoreCount = waitsForWindow ? 1 : 0;
    info.pWaitSemaphores = &submission.windowReady;
    info.pWaitDstStageMask = &stage;
    info.commandBufferCount = count;
    info.pCommandBuffers = buffers;
    info.signalSemaphoreCount = drawn ? 1 : 0;
    info.pSignalSemaphores = &drawn;
    if (result == VK_SUCCESS)
        result = vk.QueueSubmit(_context.queue(), 1, &info, submission.done);
    submission.hasBegun = false;
    if (result == VK_SUCCESS)
        submission.serial = _serial;
    else if (_error == VK_SUCCESS)
        _error = result;
    ++_serial;
    return result;
}

void VKFrames::abandon()
{
    for (auto& submission : _submissions)
    {
        if (submission.pool)
            _context.vk().ResetCommandPool(_context.device(), submission.pool, 0);
        submission.hasBegun = submission.hasUploads = submission.hasDraws = false;
    }
}

VkResult VKFrames::waitIdle()
{
    // The oldest first, because finished serials only grow.
    for (uint32_t i = 0; i < MAX_IN_FLIGHT; ++i)
        wait(_submissions[(_serial + i) % MAX_IN_FLIGHT]);
    return _error;
}

CC_BACKEND_END
