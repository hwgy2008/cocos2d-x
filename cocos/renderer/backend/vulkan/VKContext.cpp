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
#include "platform/CCPlatformConfig.h"
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
#include <windows.h>
#endif

#include "VKContext.h"

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
#include "headers/vulkan/vulkan_win32.h"
#else
#include "headers/vulkan/vulkan_android.h"
#endif

#include <algorithm>
#include <cstring>
#include <vector>

CC_BACKEND_BEGIN

namespace {

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
constexpr const char* WINDOW_EXTENSION = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
#else
constexpr const char* WINDOW_EXTENSION = VK_KHR_ANDROID_SURFACE_EXTENSION_NAME;
#endif

std::shared_ptr<VKContext> s_active;

bool contains(const std::vector<VkExtensionProperties>& extensions, const char* name)
{
    return std::any_of(extensions.begin(), extensions.end(), [name](const VkExtensionProperties& item) { return std::strcmp(item.extensionName, name) == 0; });
}

const char* vendorName(uint32_t id)
{
    switch (id)
    {
        case 0x1002: return "AMD";
        case 0x1010: return "Imagination Technologies";
        case 0x10DE: return "NVIDIA Corporation";
        case 0x13B5: return "ARM";
        case 0x1AE0: return "Google";
        case 0x5143: return "Qualcomm";
        case 0x8086: return "Intel";
        default: return "unknown vendor";
    }
}

} // namespace

const std::shared_ptr<VKContext>& VKContext::active()
{
    return s_active;
}

void VKContext::setActive(std::shared_ptr<VKContext> context)
{
    s_active = std::move(context);
}

VKContext::TestOptions& VKContext::testOptions()
{
    static TestOptions options;
    return options;
}

bool VKContext::passes(int step, std::string& problem) const
{
    if (testOptions().failingStep != step)
        return true;
    problem = "step " + std::to_string(step) + " fails for a test";
    return false;
}

std::shared_ptr<VKContext> VKContext::create(std::string& problem)
{
    std::shared_ptr<VKContext> context(new VKContext());
    if (context->passes(1, problem) && context->_vk.loadLibrary(problem) && context->createInstance(problem) && context->choosePhysicalDevice(problem) && context->createDevice(problem))
        return context;
    return nullptr;
}

VKContext::~VKContext()
{
    if (_device)
        _vk.DestroyDevice(_device, nullptr);
    if (_instance)
        _vk.DestroyInstance(_instance, nullptr);
}

bool VKContext::createInstance(std::string& problem)
{
    if (!passes(2, problem))
        return false;
    uint32_t version = 0;
    if (_vk.EnumerateInstanceVersion(&version) != VK_SUCCESS || version < VK_API_VERSION_1_1)
    {
        problem = "the system supports Vulkan 1.0 only, 1.1 is needed";
        return false;
    }
    uint32_t count = 0;
    _vk.EnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> extensions(count);
    _vk.EnumerateInstanceExtensionProperties(nullptr, &count, extensions.data());
    const char* const required[] = {VK_KHR_SURFACE_EXTENSION_NAME, WINDOW_EXTENSION};
    for (const auto name : required)
    {
        if (contains(extensions, name))
            continue;
        problem = std::string("the driver does not support ") + name;
        return false;
    }

    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pEngineName = "cocos2d-x";
    application.engineVersion = VK_MAKE_VERSION(4, 0, 0);
    application.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = static_cast<uint32_t>(std::size(required));
    info.ppEnabledExtensionNames = required;
#if COCOS2D_DEBUG > 0
    // Finds mistakes of the engine. Only there if the Vulkan SDK is installed or the app contains it.
    const char* const checker = "VK_LAYER_KHRONOS_validation";
    count = 0;
    _vk.EnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    _vk.EnumerateInstanceLayerProperties(&count, layers.data());
    if (std::any_of(layers.begin(), layers.end(), [checker](const VkLayerProperties& item) { return std::strcmp(item.layerName, checker) == 0; }))
    {
        info.enabledLayerCount = 1;
        info.ppEnabledLayerNames = &checker;
    }
#endif
    const auto result = _vk.CreateInstance(&info, nullptr, &_instance);
    if (result != VK_SUCCESS)
    {
        _instance = VK_NULL_HANDLE;
        problem = "vkCreateInstance failed: " + toString(result);
        return false;
    }
    return _vk.loadInstance(_instance, problem);
}

bool VKContext::isUsable(VkPhysicalDevice device, uint32_t& queueFamily, std::string& problem) const
{
    VkPhysicalDeviceProperties properties;
    _vk.GetPhysicalDeviceProperties(device, &properties);
    const auto fail = [&](const std::string& text) {
        problem = std::string(properties.deviceName) + " " + text;
        return false;
    };
    if (properties.apiVersion < VK_API_VERSION_1_1)
        return fail("supports Vulkan 1.0 only, 1.1 is needed");
    if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU && !testOptions().allowsSoftware)
        return fail("is a program for the CPU, which is slower than OpenGL");
    if (properties.limits.maxPerStageDescriptorSamplers < 16)
        return fail("supports less than 16 textures at once");

    uint32_t count = 0;
    _vk.EnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> extensions(count);
    _vk.EnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data());
    if (!contains(extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
        return fail(std::string("does not support ") + VK_KHR_SWAPCHAIN_EXTENSION_NAME);

    count = 0;
    _vk.GetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    _vk.GetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());
    const auto family = std::find_if(families.begin(), families.end(), [](const VkQueueFamilyProperties& item) { return (item.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0; });
    if (family == families.end())
        return fail("cannot draw");
    queueFamily = static_cast<uint32_t>(family - families.begin());
    return true;
}

bool VKContext::choosePhysicalDevice(std::string& problem)
{
    if (!passes(3, problem))
        return false;
    uint32_t count = 0;
    _vk.EnumeratePhysicalDevices(_instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    _vk.EnumeratePhysicalDevices(_instance, &count, devices.data());
    std::string reason = "there is no device that supports Vulkan";

    const auto rank = [](VkPhysicalDeviceType type) {
        return type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : type == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 1 : 0;
    };
    int best = -1;
    for (const auto device : devices)
    {
        uint32_t queueFamily = 0;
        VkPhysicalDeviceProperties properties;
        _vk.GetPhysicalDeviceProperties(device, &properties);
        if (rank(properties.deviceType) <= best || !isUsable(device, queueFamily, reason))
            continue;
        best = rank(properties.deviceType);
        _physicalDevice = device;
        _queueFamily = queueFamily;
        _properties = properties;
    }
    if (!_physicalDevice)
    {
        problem = reason;
        return false;
    }
    _vk.GetPhysicalDeviceMemoryProperties(_physicalDevice, &_memoryProperties);

    // The specification guarantees one of the last two.
    for (const auto format : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT})
        if (!_depthStencilFormat && supportsFormat(format, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
            _depthStencilFormat = format;
    if (!_depthStencilFormat)
    {
        problem = std::string(_properties.deviceName) + " has no format for depth and stencil";
        return false;
    }
    return true;
}

bool VKContext::createDevice(std::string& problem)
{
    if (!passes(4, problem))
        return false;
    uint32_t count = 0;
    _vk.EnumerateDeviceExtensionProperties(_physicalDevice, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> known(count);
    _vk.EnumerateDeviceExtensionProperties(_physicalDevice, nullptr, &count, known.data());
    std::vector<const char*> extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    VkPhysicalDeviceLineRasterizationFeaturesEXT lines{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    const bool knowsLines = contains(known, VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME);
    if (knowsLines)
        supported.pNext = &lines;
    VkPhysicalDeviceDepthClipControlFeaturesEXT clip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    const bool knowsClip = contains(known, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
    if (knowsClip)
    {
        clip.pNext = supported.pNext;
        supported.pNext = &clip;
    }
    _vk.GetPhysicalDeviceFeatures2(_physicalDevice, &supported);

    VkPhysicalDeviceFeatures enabled{};
    enabled.robustBufferAccess = supported.features.robustBufferAccess; // Wrong indices of a game must not reach other memory.
    enabled.fullDrawIndexUint32 = supported.features.fullDrawIndexUint32;
    enabled.largePoints = supported.features.largePoints;
    enabled.wideLines = supported.features.wideLines;
    enabled.textureCompressionBC = supported.features.textureCompressionBC;
    enabled.textureCompressionETC2 = supported.features.textureCompressionETC2;
    enabled.textureCompressionASTC_LDR = supported.features.textureCompressionASTC_LDR;
    if (testOptions().isMinimal)
        enabled = {};
    _features.wideLines = enabled.wideLines;
    _features.textureCompressionBC = enabled.textureCompressionBC;
    _features.textureCompressionETC2 = enabled.textureCompressionETC2;
    _features.textureCompressionASTC = enabled.textureCompressionASTC_LDR;
    _features.bresenhamLines = knowsLines && lines.bresenhamLines && !testOptions().isMinimal;

    _features.depthClipControl = knowsClip && clip.depthClipControl && !testOptions().isMinimal;

    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    VkPhysicalDeviceLineRasterizationFeaturesEXT usedLines{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
    if (_features.bresenhamLines)
    {
        extensions.push_back(VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME);
        usedLines.bresenhamLines = VK_TRUE;
        info.pNext = &usedLines;
    }
    VkPhysicalDeviceDepthClipControlFeaturesEXT usedClip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    if (_features.depthClipControl)
    {
        extensions.push_back(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
        usedClip.depthClipControl = VK_TRUE;
        usedClip.pNext = const_cast<void*>(info.pNext);
        info.pNext = &usedClip;
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = _queueFamily;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    info.pEnabledFeatures = &enabled;
    const auto result = _vk.CreateDevice(_physicalDevice, &info, nullptr, &_device);
    if (result != VK_SUCCESS)
    {
        _device = VK_NULL_HANDLE;
        problem = std::string("vkCreateDevice failed on ") + _properties.deviceName + ": " + toString(result);
        return false;
    }
    if (!_vk.loadDevice(_device, problem))
        return false;
    if (const auto intercept = testOptions().intercept)
        intercept(_vk);
    _vk.GetDeviceQueue(_device, _queueFamily, 0, &_queue);
    describe();
    return true;
}

bool VKContext::recreateDevice(std::string& problem)
{
    if (_device)
        _vk.DestroyDevice(_device, nullptr);
    _device = VK_NULL_HANDLE;
    return createDevice(problem);
}

void VKContext::describe()
{
    const auto version = [](uint32_t value) { return std::to_string(VK_API_VERSION_MAJOR(value)) + "." + std::to_string(VK_API_VERSION_MINOR(value)) + "." + std::to_string(VK_API_VERSION_PATCH(value)); };
    _caps.vendor = vendorName(_properties.vendorID);
    _caps.renderer = _properties.deviceName;
    _caps.version = "Vulkan " + version(_properties.apiVersion);
    _caps.extensions.clear();
    _caps.maxVertexAttributes = static_cast<int>(std::min(_properties.limits.maxVertexInputAttributes, MAX_VERTEX_ATTRIBUTES));
    _caps.maxTextureSize = static_cast<int>(_properties.limits.maxImageDimension2D);
    _caps.maxTextureUnits = static_cast<int>(std::min(_properties.limits.maxPerStageDescriptorSamplers, 32u));
    const auto feature = [this](FeatureType type) -> bool& { return _caps.features[static_cast<std::size_t>(type)]; };
    feature(FeatureType::ETC1) = feature(FeatureType::ETC2) = _features.textureCompressionETC2; // Every ETC1 image is one of ETC2.
    feature(FeatureType::ASTC) = _features.textureCompressionASTC;
    feature(FeatureType::S3TC) = _features.textureCompressionBC;
    feature(FeatureType::IMG_FORMAT_BGRA8888) = true;
    feature(FeatureType::DISCARD_FRAMEBUFFER) = true;
    feature(FeatureType::PACKED_DEPTH_STENCIL) = true;
    feature(FeatureType::DEPTH24) = _depthStencilFormat == VK_FORMAT_D24_UNORM_S8_UINT;
}

bool VKContext::supportsFormat(VkFormat format, VkFormatFeatureFlags features) const
{
    const bool isOptional = format == VK_FORMAT_R5G6B5_UNORM_PACK16 || format == VK_FORMAT_R4G4B4A4_UNORM_PACK16 || format == VK_FORMAT_D24_UNORM_S8_UINT;
    if (isOptional && testOptions().isMinimal)
        return false;
    VkFormatProperties properties;
    _vk.GetPhysicalDeviceFormatProperties(_physicalDevice, format, &properties);
    return (properties.optimalTilingFeatures & features) == features;
}

bool VKContext::supportsVertexFormat(VkFormat format) const
{
    VkFormatProperties properties;
    _vk.GetPhysicalDeviceFormatProperties(_physicalDevice, format, &properties);
    return (properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0;
}

int VKContext::findMemoryType(uint32_t allowedTypes, VkMemoryPropertyFlags properties) const
{
    for (uint32_t i = 0; i < _memoryProperties.memoryTypeCount; ++i)
        if ((allowedTypes & (1u << i)) && (_memoryProperties.memoryTypes[i].propertyFlags & properties) == properties)
            return static_cast<int>(i);
    return -1;
}

VkSurfaceKHR VKContext::createSurface(void* window, std::string& problem)
{
    VkSurfaceKHR surface = VK_NULL_HANDLE;
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    info.hinstance = GetModuleHandleW(nullptr);
    info.hwnd = static_cast<HWND>(window);
    const auto createSurface = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(_vk.GetInstanceProcAddr(_instance, "vkCreateWin32SurfaceKHR"));
#else
    VkAndroidSurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    info.window = static_cast<ANativeWindow*>(window);
    const auto createSurface = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(_vk.GetInstanceProcAddr(_instance, "vkCreateAndroidSurfaceKHR"));
#endif
    const auto result = createSurface ? createSurface(_instance, &info, nullptr, &surface) : VK_ERROR_EXTENSION_NOT_PRESENT;
    if (result == VK_SUCCESS)
        return surface;
    problem = "no surface for the window: " + toString(result);
    return VK_NULL_HANDLE;
}

bool VKContext::supportsWindow(void* window, std::string& problem)
{
    if (!passes(5, problem))
        return false;
    const auto surface = createSurface(window, problem);
    if (!surface)
        return false;
    VkBool32 canPresent = VK_FALSE;
    uint32_t formatCount = 0;
    _vk.GetPhysicalDeviceSurfaceSupportKHR(_physicalDevice, _queueFamily, surface, &canPresent);
    if (canPresent)
        _vk.GetPhysicalDeviceSurfaceFormatsKHR(_physicalDevice, surface, &formatCount, nullptr);
    _vk.DestroySurfaceKHR(_instance, surface, nullptr);
    if (canPresent && formatCount)
        return true;
    problem = std::string(_properties.deviceName) + " cannot show images in the window";
    return false;
}

CC_BACKEND_END
