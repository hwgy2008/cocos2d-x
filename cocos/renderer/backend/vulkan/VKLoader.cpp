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
#include "VKLoader.h"

#include "platform/CCPlatformConfig.h"

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

CC_BACKEND_BEGIN

namespace {

/** Stays loaded until the process ends. Some drivers do not survive being unloaded. */
PFN_vkGetInstanceProcAddr loadEntryPoint()
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    static const HMODULE library = LoadLibraryExA("vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(library, "vkGetInstanceProcAddr"))) : nullptr;
#else
    static void* const library = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    return library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr")) : nullptr;
#endif
}

} // namespace

#define CC_VK_LOAD(name)                                                                 \
    name = reinterpret_cast<PFN_vk##name>(load("vk" #name));                             \
    if (!name)                                                                           \
    {                                                                                    \
        problem = "the Vulkan driver has no function vk" #name;                          \
        return false;                                                                    \
    }

bool VKFunctions::loadLibrary(std::string& problem)
{
    GetInstanceProcAddr = loadEntryPoint();
    if (!GetInstanceProcAddr)
    {
        problem = "the system has no Vulkan library";
        return false;
    }
    const auto load = [this](const char* name) { return GetInstanceProcAddr(nullptr, name); };
    if (!load("vkEnumerateInstanceVersion"))
    {
        problem = "the system supports Vulkan 1.0 only, 1.1 is needed";
        return false;
    }
    CC_VK_GLOBAL_FUNCTIONS(CC_VK_LOAD)
    return true;
}

bool VKFunctions::loadInstance(VkInstance instance, std::string& problem)
{
    const auto load = [this, instance](const char* name) { return GetInstanceProcAddr(instance, name); };
    CC_VK_INSTANCE_FUNCTIONS(CC_VK_LOAD)
    return true;
}

bool VKFunctions::loadDevice(VkDevice device, std::string& problem)
{
    const auto load = [this, device](const char* name) { return GetDeviceProcAddr(device, name); };
    CC_VK_DEVICE_FUNCTIONS(CC_VK_LOAD)
    return true;
}

std::string toString(VkResult result)
{
    switch (result)
    {
#define CC_VK_CASE(name) case name: return #name;
        CC_VK_CASE(VK_SUCCESS)
        CC_VK_CASE(VK_NOT_READY)
        CC_VK_CASE(VK_TIMEOUT)
        CC_VK_CASE(VK_INCOMPLETE)
        CC_VK_CASE(VK_SUBOPTIMAL_KHR)
        CC_VK_CASE(VK_ERROR_OUT_OF_HOST_MEMORY)
        CC_VK_CASE(VK_ERROR_OUT_OF_DEVICE_MEMORY)
        CC_VK_CASE(VK_ERROR_INITIALIZATION_FAILED)
        CC_VK_CASE(VK_ERROR_DEVICE_LOST)
        CC_VK_CASE(VK_ERROR_MEMORY_MAP_FAILED)
        CC_VK_CASE(VK_ERROR_LAYER_NOT_PRESENT)
        CC_VK_CASE(VK_ERROR_EXTENSION_NOT_PRESENT)
        CC_VK_CASE(VK_ERROR_FEATURE_NOT_PRESENT)
        CC_VK_CASE(VK_ERROR_INCOMPATIBLE_DRIVER)
        CC_VK_CASE(VK_ERROR_TOO_MANY_OBJECTS)
        CC_VK_CASE(VK_ERROR_FORMAT_NOT_SUPPORTED)
        CC_VK_CASE(VK_ERROR_SURFACE_LOST_KHR)
        CC_VK_CASE(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
        CC_VK_CASE(VK_ERROR_OUT_OF_DATE_KHR)
#undef CC_VK_CASE
        default: return "VkResult " + std::to_string(static_cast<int>(result));
    }
}

CC_BACKEND_END
