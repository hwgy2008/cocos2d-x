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

#include <map>
#include <string>
#include <vector>

namespace cocos2d
{
namespace backend
{
class RenderExecutor;
struct VKFunctions;
}
}

/**
 * Watches every call of Vulkan and reports what the specification forbids. It repeats what the GPU will do in the order of
 * the submissions and keeps the state of every image, semaphore and object, independent of what the engine believes.
 *
 * It finds: wrong image layouts, missing or insufficient barriers, use or destruction of objects the GPU still uses,
 * memory that is written while the GPU reads it, overlapping memory, copies and draws outside of their buffers or images,
 * state that a draw needs and does not have, and objects that are never destroyed.
 */
class VKChecker
{
public:
    /** Pass it to VKContext::TestOptions::intercept. */
    static void intercept(cocos2d::backend::VKFunctions& vk);
    /**
     * Sets VKContext::TestOptions, for tests that cannot include it. Call it before the first window.
     * @param allowsSoftware Accept a device that is a program for the CPU.
     * @param failingStep The step of creating the device that fails, 0 for none.
     * @param checks Whether to watch the calls.
     * @param drawsUpright See VKContext::TestOptions, like isMinimal.
     */
    static void configure(bool allowsSoftware, int failingStep, bool checks, bool drawsUpright, bool isMinimal);
    /** From now on the driver answers that the device is lost, until it was created again. Call it where the executor runs. */
    static void loseDevice(cocos2d::backend::RenderExecutor& executor);
    /** From now on one of so many calls that create something fails for lack of memory, and few submissions. 0 ends that. */
    static void failSometimes(unsigned int interval, unsigned int seed);
    /** Everything that was found since the last call. */
    static std::vector<std::string> takeErrors();
    /** How many objects of every kind exist, and how much memory is allocated. Empty if nothing is watched. */
    static std::map<std::string, int> countObjects();
    /** Memory and pipelines of the executor. Call it where the executor runs. */
    static std::string describeResources(cocos2d::backend::RenderExecutor& executor);
    /** What was checked, to be sure that it was not nothing. */
    static std::string describeWork();
};
