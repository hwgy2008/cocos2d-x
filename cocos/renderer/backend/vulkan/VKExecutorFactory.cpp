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
#include "VKExecutor.h"

#include "platform/CCFileUtils.h"

CC_BACKEND_BEGIN

// This file runs on the main thread. The executor itself must not use anything of the engine above the backend.
namespace {

#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
constexpr const char* PLATFORM = "android-vulkan";
#else
constexpr const char* PLATFORM = "windows-vulkan";
#endif

const unsigned char ENGINE_SHADERS[] = {
#include "EngineShadersVulkan.inl"
};

void addFile(ShaderLibrary& library, const std::string& path)
{
    const auto files = FileUtils::getInstance();
    if (!files->isFileExist(path))
        return;
    const auto data = files->getDataFromFile(path);
    std::string problem;
    if (!library.add({reinterpret_cast<const char*>(data.getBytes()), static_cast<std::size_t>(data.getSize())}, PLATFORM, problem))
        CCLOGERROR("cocos2d: the shader package %s is not used: %s", path.c_str(), problem.c_str());
}

} // namespace

std::unique_ptr<RenderExecutor> createVulkanExecutor(ExecutorReports& reports)
{
    // What is added first wins, so a package the game has downloaded replaces the programs it came with.
    VKExecutor::Options options;
    const auto writable = FileUtils::getInstance()->getWritablePath();
    const std::string name = std::string("shaders-") + PLATFORM + ".ccsl";
    addFile(options.shaders, writable + name);
    addFile(options.shaders, name);
    std::string problem;
    if (!options.shaders.add({reinterpret_cast<const char*>(ENGINE_SHADERS), sizeof(ENGINE_SHADERS)}, PLATFORM, problem))
        CCLOGERROR("cocos2d: the shaders of the engine cannot be used: %s", problem.c_str());
    options.pipelineCachePath = writable + "vulkan-pipelines.bin";
    return std::make_unique<VKExecutor>(reports, VKContext::active(), std::move(options));
}

CC_BACKEND_END
