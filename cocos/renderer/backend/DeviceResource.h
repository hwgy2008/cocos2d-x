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

#include "Macros.h"

#include <cstdint>
#include <string>

CC_BACKEND_BEGIN

class Device;

/**
 * Common part of the objects the main thread uses to refer to graphics resources. Lets the device find them
 * when the graphics context has to be rebuilt, and keeps objects that outlive the device from recording.
 * They are created and used on the main thread. Only the last reference may go away on another thread.
 */
class DeviceResource
{
protected:
    DeviceResource();
    virtual ~DeviceResource();
    DeviceResource(const DeviceResource&) = delete;
    DeviceResource& operator=(const DeviceResource&) = delete;

    /**
     * The device to record into. nullptr when the device this object belongs to is closed, or when called from
     * a thread other than the main thread, which is reported as an error.
     */
    Device* recordingDevice(const char* operation) const;
    /** The device this object belongs to, nullptr when it is closed. For destructors, which run on any thread. */
    Device* device() const;

private:
    friend class Device;
    virtual void restoreAfterContextLoss() = 0;
    virtual std::string describe() const = 0;

    uint32_t _deviceEpoch = 0;
    DeviceResource* _previous = nullptr;
    DeviceResource* _next = nullptr;
};

CC_BACKEND_END
