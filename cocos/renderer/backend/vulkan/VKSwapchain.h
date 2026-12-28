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

#include "VKFrames.h"

#include <functional>

CC_BACKEND_BEGIN

/** The images of the window. They are created when the first frame is drawn, and again whenever the window changes. */
class VKSwapchain
{
public:
    /** @param onImageDestroyed Is called with every view that goes away, after the GPU has finished using it. */
    VKSwapchain(VKContext& context, VKFrames& frames, std::function<void(VkImageView)> onImageDestroyed);
    ~VKSwapchain() { release(); }

    void setWindow(VKWindow* window);
    /** Takes the next image. False if nothing can be shown at the moment, for example because the window is minimized. */
    bool acquire();
    /** Whether an image was acquired that was not shown yet. */
    bool isAcquired() const { return _isAcquired; }
    /** Shows the image after `drawn()` was signaled. Anything but VK_SUCCESS has to be handled by the caller. */
    VkResult present();
    /** Stops using the window. When this returns, it can go away. */
    void release();

    VkImage image() const { return _images[_index].image; }
    VkImageView view() const { return _images[_index].view; }
    VkSemaphore drawn() const { return _images[_index].drawn; }
    VkFormat format() const { return _format; }
    VkExtent2D extent() const { return _extent; }
    bool canBeRead() const { return _canBeRead; }
    /** What went wrong since the last call, empty if nothing did. */
    std::string takeProblem() { return std::exchange(_problem, {}); }

private:
    struct Image
    {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkSemaphore drawn = VK_NULL_HANDLE;
    };

    bool create();
    void destroyImages();
    VkPresentModeKHR choosePresentMode() const;
    bool hasNewSize() const;

    VKContext& _context;
    VKFrames& _frames;
    std::function<void(VkImageView)> _onImageDestroyed;
    VKWindow* _window = nullptr;
    void* _surfaceWindow = nullptr; ///< The window _surface was made for.
    VkSurfaceKHR _surface = VK_NULL_HANDLE;
    VkSwapchainKHR _swapchain = VK_NULL_HANDLE;
    std::vector<Image> _images;
    VkFormat _format = VK_FORMAT_UNDEFINED;
    VkExtent2D _extent{};
    int _swapInterval = 1;
    uint32_t _index = 0;
    bool _isAcquired = false;
    bool _isOutdated = false;
    bool _canBeRead = false;
    std::string _problem;
};

CC_BACKEND_END
