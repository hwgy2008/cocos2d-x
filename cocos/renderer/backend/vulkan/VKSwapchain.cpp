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
#include "VKSwapchain.h"

#include <algorithm>

CC_BACKEND_BEGIN

namespace {
constexpr uint64_t ACQUIRE_TIMEOUT = 1000000000; ///< One second. Then the frame is not shown, and the next one tries again.
constexpr uint32_t IMAGE_COUNT = 3;              ///< One is shown, one waits for the display, one is drawn to.
}

VKSwapchain::VKSwapchain(VKContext& context, VKFrames& frames, std::function<void(VkImageView)> onImageDestroyed)
: _context(context)
, _frames(frames)
, _onImageDestroyed(std::move(onImageDestroyed))
{
}

void VKSwapchain::setWindow(VKWindow* window)
{
    if (_window == window)
        return;
    release();
    _window = window;
}

void VKSwapchain::destroyImages()
{
    for (auto& image : _images)
    {
        if (image.view)
        {
            _onImageDestroyed(image.view);
            _context.vk().DestroyImageView(_context.device(), image.view, nullptr);
        }
        if (image.drawn)
            _context.vk().DestroySemaphore(_context.device(), image.drawn, nullptr);
    }
    _images.clear();
    _isAcquired = false;
}

void VKSwapchain::release()
{
    if (!_surface)
        return;
    _context.vk().DeviceWaitIdle(_context.device()); // Showing an image is not covered by the fences.
    destroyImages();
    if (_swapchain)
        _context.vk().DestroySwapchainKHR(_context.device(), _swapchain, nullptr);
    _context.vk().DestroySurfaceKHR(_context.instance(), _surface, nullptr);
    _swapchain = VK_NULL_HANDLE;
    _surface = VK_NULL_HANDLE;
    _surfaceWindow = nullptr;
}

VkPresentModeKHR VKSwapchain::choosePresentMode() const
{
    if (_swapInterval > 0)
        return VK_PRESENT_MODE_FIFO_KHR; // Always supported.
    uint32_t count = 0;
    _context.vk().GetPhysicalDeviceSurfacePresentModesKHR(_context.physicalDevice(), _surface, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    _context.vk().GetPhysicalDeviceSurfacePresentModesKHR(_context.physicalDevice(), _surface, &count, modes.data());
    for (const auto mode : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
        if (std::find(modes.begin(), modes.end(), mode) != modes.end())
            return mode;
    return VK_PRESENT_MODE_FIFO_KHR;
}

bool VKSwapchain::hasNewSize() const
{
    VkSurfaceCapabilitiesKHR capabilities;
    if (_context.vk().GetPhysicalDeviceSurfaceCapabilitiesKHR(_context.physicalDevice(), _surface, &capabilities) != VK_SUCCESS)
        return true;
    return capabilities.currentExtent.width != _extent.width || capabilities.currentExtent.height != _extent.height;
}

bool VKSwapchain::create()
{
    const auto& vk = _context.vk();
    if (!_window || !_window->window())
    {
        release();
        return false;
    }
    if (_surfaceWindow != _window->window())
    {
        release();
        _surface = _context.createSurface(_window->window(), _problem);
        if (!_surface)
            return false;
        _surfaceWindow = _window->window();
        VkBool32 canPresent = VK_FALSE;
        vk.GetPhysicalDeviceSurfaceSupportKHR(_context.physicalDevice(), _context.queueFamily(), _surface, &canPresent);
        if (!canPresent)
        {
            _problem = "the device cannot show images in the new window";
            release();
            return false;
        }
    }

    VkSurfaceCapabilitiesKHR capabilities;
    auto result = vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(_context.physicalDevice(), _surface, &capabilities);
    if (result != VK_SUCCESS)
    {
        _problem = "the window cannot be drawn to: " + toString(result);
        release();
        return false;
    }
    if (!capabilities.currentExtent.width || !capabilities.currentExtent.height)
        return false; // Minimized.

    uint32_t count = 0;
    vk.GetPhysicalDeviceSurfaceFormatsKHR(_context.physicalDevice(), _surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vk.GetPhysicalDeviceSurfaceFormatsKHR(_context.physicalDevice(), _surface, &count, formats.data());
    // Colors are stored as the game calculates them, as OpenGL does.
    const auto format = std::find_if(formats.begin(), formats.end(), [](const VkSurfaceFormatKHR& item) {
        return item.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && (item.format == VK_FORMAT_R8G8B8A8_UNORM || item.format == VK_FORMAT_B8G8R8A8_UNORM);
    });
    if (format == formats.end())
    {
        _problem = "the window supports no format with 8 bits per channel";
        return false;
    }

    _swapInterval = _window->swapInterval();
    _canBeRead = (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    const auto old = _swapchain;
    if (old)
        vk.DeviceWaitIdle(_context.device());
    destroyImages();

    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = _surface;
    info.minImageCount = std::max(IMAGE_COUNT, capabilities.minImageCount);
    if (capabilities.maxImageCount)
        info.minImageCount = std::min(info.minImageCount, capabilities.maxImageCount);
    info.imageFormat = format->format;
    info.imageColorSpace = format->colorSpace;
    info.imageExtent = capabilities.currentExtent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (_canBeRead ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    // The system rotates for displays that are mounted in another direction. Doing it here needs other vertex shaders.
    info.preTransform = (capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : capabilities.currentTransform;
    info.compositeAlpha = (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    info.presentMode = choosePresentMode();
    info.clipped = VK_FALSE; // Pixels behind other windows are read by screenshots.
    info.oldSwapchain = old;
    result = vk.CreateSwapchainKHR(_context.device(), &info, nullptr, &_swapchain);
    if (old)
        vk.DestroySwapchainKHR(_context.device(), old, nullptr);
    if (result != VK_SUCCESS)
    {
        _swapchain = VK_NULL_HANDLE;
        _problem = "the images of the window could not be created: " + toString(result);
        if (result == VK_ERROR_SURFACE_LOST_KHR)
            release();
        return false;
    }
    _format = info.imageFormat;
    _extent = info.imageExtent;

    vk.GetSwapchainImagesKHR(_context.device(), _swapchain, &count, nullptr);
    std::vector<VkImage> images(count);
    vk.GetSwapchainImagesKHR(_context.device(), _swapchain, &count, images.data());
    for (const auto image : images)
    {
        auto& item = _images.emplace_back();
        item.image = image;
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = _format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (created(vk.CreateImageView(_context.device(), &view, nullptr, &item.view), item.view) == VK_SUCCESS && created(vk.CreateSemaphore(_context.device(), &semaphore, nullptr, &item.drawn), item.drawn) == VK_SUCCESS)
            continue;
        _problem = "out of memory for the images of the window";
        release();
        return false;
    }
    _isOutdated = false;
    return true;
}

bool VKSwapchain::acquire()
{
    if (_isAcquired)
        return true;
    if (_window && (_window->window() != _surfaceWindow || _window->swapInterval() != _swapInterval))
        _isOutdated = true;
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        if ((!_swapchain || _isOutdated) && !create())
            return false;
        const auto result = _context.vk().AcquireNextImageKHR(_context.device(), _swapchain, ACQUIRE_TIMEOUT, _frames.windowReady(), VK_NULL_HANDLE, &_index);
        if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
        {
            _isAcquired = true;
            return true;
        }
        _isOutdated = true;
        if (result == VK_ERROR_SURFACE_LOST_KHR)
            release();
        else if (result == VK_TIMEOUT || result == VK_NOT_READY)
            _isOutdated = false;
        if (result != VK_ERROR_OUT_OF_DATE_KHR && result != VK_ERROR_SURFACE_LOST_KHR)
            return false;
    }
    return false;
}

VkResult VKSwapchain::present()
{
    _isAcquired = false;
    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &_images[_index].drawn;
    info.swapchainCount = 1;
    info.pSwapchains = &_swapchain;
    info.pImageIndices = &_index;
    const auto result = _context.vk().QueuePresentKHR(_context.queue(), &info);
    switch (result)
    {
        case VK_SUBOPTIMAL_KHR:
            // Android reports it in every frame while the device is held in another direction than the display is mounted.
            _isOutdated = hasNewSize();
            return VK_SUCCESS;
        case VK_ERROR_OUT_OF_DATE_KHR:
            _isOutdated = true;
            return VK_SUCCESS;
        case VK_ERROR_SURFACE_LOST_KHR:
            release();
            return VK_SUCCESS;
        default:
            return result;
    }
}

CC_BACKEND_END
