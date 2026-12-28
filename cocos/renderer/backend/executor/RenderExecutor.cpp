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

#include "RenderExecutor.h"

#ifdef CC_USE_VULKAN
#include "renderer/backend/vulkan/VKExecutor.h"
#endif

CC_BACKEND_BEGIN

namespace {
RenderExecutorFactory s_factory = nullptr;
}

void setRenderExecutorFactory(RenderExecutorFactory factory)
{
    s_factory = factory;
}

std::unique_ptr<RenderExecutor> createRenderExecutor(ExecutorReports& reports)
{
    if (s_factory)
        return s_factory(reports);
#ifdef CC_USE_VULKAN
    if (VKContext::active())
        return createVulkanExecutor(reports);
#endif
    return createPlatformExecutor(reports);
}

void ExecutorReports::error(std::string message)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_errors.size() < MAX_PENDING_ERRORS)
        _errors.push_back(std::move(message));
    _pending.store(true, std::memory_order_release);
}

void ExecutorReports::contextLost()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _contextLost = true;
    _pending.store(true, std::memory_order_release);
}

bool ExecutorReports::take(std::vector<std::string>& errors, bool& contextLost)
{
    if (!_pending.load(std::memory_order_acquire))
        return false;
    std::lock_guard<std::mutex> lock(_mutex);
    errors = std::move(_errors);
    _errors.clear();
    contextLost = _contextLost;
    _contextLost = false;
    _pending.store(false, std::memory_order_relaxed);
    return true;
}

CC_BACKEND_END
