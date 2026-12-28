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

#include "RangeAllocator.h"
#include "VKContext.h"

#include <deque>
#include <functional>
#include <memory>

CC_BACKEND_BEGIN

/** Keeps what the GPU may still use until the submission that used it last has finished. */
template <typename T>
class VKRetired
{
public:
    void add(uint64_t serial, T item) { _items.push_back({serial, std::move(item)}); }
    /** Serials only grow, so the oldest is always in front. */
    template <typename Function>
    void collect(uint64_t completed, Function&& release)
    {
        for (; !_items.empty() && _items.front().first <= completed; _items.pop_front())
            release(_items.front().second);
    }
    void clear() { _items.clear(); }

private:
    std::deque<std::pair<uint64_t, T>> _items;
};

/** What a pool needs to know about its environment. */
struct VKMemoryStatistics
{
    uint64_t allocatedBytes = 0; ///< Taken from the driver.
    uint64_t usedBytes = 0;      ///< Handed out.
};

/** A part of a big buffer that the CPU can write to directly. */
struct VKSlice
{
    VkBuffer buffer = VK_NULL_HANDLE;
    uint32_t offset = 0;
    uint32_t size = 0; ///< At least what was asked for.
    uint8_t* memory = nullptr;
    uint32_t block = 0, range = RangeAllocator::NONE;

    bool isValid() const { return buffer != VK_NULL_HANDLE; }
};

/** Suballocates buffers from blocks, because a device only supports a few thousand allocations. */
class VKBufferPool
{
public:
    enum class Purpose
    {
        DRAWING,  ///< Vertices, indices and uniforms. In video memory if the CPU can write there.
        STAGING,  ///< Data on its way to an image.
        READBACK, ///< Pixels on their way to the CPU.
    };

    /**
     * @param blockSize Of the biggest blocks. The first ones are smaller, so that a small game does not pay for a big one.
     * @param onBufferDestroyed Is called with every buffer that is given back.
     */
    VKBufferPool(VKContext& context, Purpose purpose, uint32_t blockSize, std::function<void(VkBuffer)> onBufferDestroyed = nullptr);
    ~VKBufferPool();

    /** The result is not valid if memory is exhausted. */
    VKSlice allocate(uint32_t size, uint32_t alignment);
    /** The GPU must not use it any more. */
    void free(const VKSlice& slice);
    /** Makes what the GPU wrote visible to the CPU. */
    void invalidate(const VKSlice& slice);
    /** Gives blocks back that were empty for some time. Call once per frame. */
    void trim(bool everything = false);
    VKMemoryStatistics statistics() const;

private:
    struct Block
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* data = nullptr;
        uint32_t size = 0;
        uint32_t unusedFrames = 0;
        bool isCoherent = true;
        std::unique_ptr<RangeAllocator> ranges;
    };

    bool create(Block& block, uint32_t size);
    void destroy(Block& block);

    VKContext& _context;
    const Purpose _purpose;
    const uint32_t _blockSize;
    const std::function<void(VkBuffer)> _onBufferDestroyed;
    std::vector<Block> _blocks; ///< Keeps empty entries, because slices know their index.
};

/** Memory of one image. */
struct VKImageMemory
{
    uint32_t type = 0;
    uint32_t block = RangeAllocator::NONE, range = RangeAllocator::NONE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
};

/** Suballocates video memory for images. Big ones get an allocation of their own. */
class VKImagePool
{
public:
    explicit VKImagePool(VKContext& context)
    : _context(context)
    {
    }
    ~VKImagePool();

    /** Finds memory for the image and binds it. False if memory is exhausted. */
    bool allocate(VkImage image, VKImageMemory& memory);
    /** The image has to be destroyed already. */
    void free(const VKImageMemory& memory);
    void trim(bool everything = false);
    VKMemoryStatistics statistics() const { return _statistics; }

private:
    static constexpr uint32_t BLOCK_SIZE = 16 * 1024 * 1024; ///< Of the biggest blocks, see VKBufferPool.
    static constexpr uint32_t UNUSED_FRAME_LIMIT = 120;

    struct Block
    {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint32_t size = 0;
        uint32_t type = 0;
        uint32_t unusedFrames = 0;
        std::unique_ptr<RangeAllocator> ranges;
    };

    VkDeviceMemory allocateMemory(VkDeviceSize size, uint32_t type);
    void freeMemory(VkDeviceMemory memory, VkDeviceSize size);

    VKContext& _context;
    std::vector<Block> _blocks; ///< Keeps empty entries, because images know their index.
    std::vector<std::pair<VkDeviceMemory, VkDeviceSize>> _single; ///< Allocations for one image.
    VKMemoryStatistics _statistics;
};

CC_BACKEND_END
