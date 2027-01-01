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
#include "Types.h"
#include "DeviceResource.h"
#include "Handle.h"
#include "base/CCRef.h"

#include <vector>

CC_BACKEND_BEGIN

/**
 * @addtogroup _backend
 * @{
 */

/**
 * @brief Used to store vertex and index data data.
 */
class CC_DLL Buffer : public cocos2d::Ref, private DeviceResource
{
public:
    /**
     * @brief Update buffer data. The data is copied, it can be changed or freed right after the call.
     * @param data Specifies a pointer to data that will be copied into the data store for initialization.
     * @param size Specifies the size in bytes of the data store region being replaced.
     * @see `updateSubData(void* data, unsigned int offset, unsigned int size)`
     */
    void updateData(void* data, std::size_t size);

    /**
     * @brief Update buffer sub-region data. The data is copied, it can be changed or freed right after the call.
     * @param data Specifies a pointer to the new data that will be copied into the data store.
     * @param offset Specifies the offset into the buffer object's data store where data replacement will begin, measured in bytes.
     * @param size Specifies the size in bytes of the data store region being replaced.
     * @note Not possible with BufferUsage::STREAM.
     * @see `updateData(void* data, unsigned int size)`
     */
    void updateSubData(void* data, std::size_t offset, std::size_t size);

    /**
     * Same as updateData without the copy: the caller writes the new content into the returned memory.
     * @param size Specifies the size in bytes of the new content.
     * @param stride Bytes of one vertex. BufferUsage::STREAM buffers with the same one can be drawn one after the other without
     *               setting the vertex attributes again. It has no other effect.
     * @return Memory to fill completely before calling any other backend function, nullptr if memory is exhausted.
     */
    void* replaceData(std::size_t size, std::size_t stride = 16);

    /**
     * By default, static buffer data will automatically stored when it comes to foreground.
     * This function is used to indicate whether external data needs to be used to update the buffer instead of using the default stored data.
     * @param needDefaultStoredData Specifies whether to use the default stored data.
     */
    void usingDefaultStoredData(bool needDefaultStoredData);

    /**
     * Get buffer size in bytes.
     * @return The buffer size in bytes.
     */
    std::size_t getSize() const { return _size; }

    /** Bytes given to the last updateData() or replaceData(). Partial updates have to stay inside of them. */
    std::size_t getContentSize() const { return _allocated; }

    /// True after the content was lost, with the graphics context or for lack of memory, until updateData provides it again.
    bool isContentLost() const { return _contentLost; }

    /// Names the buffer in recorded commands.
    BufferHandle getHandle() const { return _handle; }

private:
    friend class Device;
    Buffer(std::size_t size, BufferType type, BufferUsage usage);
    virtual ~Buffer();

    void recordCreate();
    bool recordUpdate(const void* data, std::size_t offset, std::size_t size, bool replaceAll); // false if it is lost
    void restoreAfterContextLoss() override;
    std::string describe() const override;
    void storeForRestore(const void* data, std::size_t offset, std::size_t size);

    BufferHandle _handle;
    BufferUsage _usage;
    BufferType _type;
    std::size_t _size;          ///< Capacity in bytes.
    std::size_t _allocated = 0; ///< Bytes defined by the last full update.
    bool _needDefaultStoredData = true;
    bool _contentLost = false;
    std::vector<char> _stored;  ///< Content of a static buffer, only kept where the graphics context can be lost.
};

// end of _backend group
/// @}
CC_BACKEND_END
