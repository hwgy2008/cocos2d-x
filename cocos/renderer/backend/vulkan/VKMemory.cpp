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
#include "VKMemory.h"

#include <algorithm>

CC_BACKEND_BEGIN

namespace {
constexpr uint32_t UNUSED_BLOCK_LIMIT = 120; ///< Frames until an empty block is given back.

/** Every block is as big as all before it together, from a quarter of the biggest size on. */
template <typename Block>
uint32_t nextBlockSize(const std::vector<Block>& blocks, uint32_t biggest)
{
    uint64_t sum = 0;
    for (const auto& block : blocks)
        sum += block.size;
    return static_cast<uint32_t>(std::clamp<uint64_t>(sum, biggest / 4, biggest));
}
}

VKBufferPool::VKBufferPool(VKContext& context, Purpose purpose, uint32_t blockSize, std::function<void(VkBuffer)> onBufferDestroyed)
: _context(context)
, _purpose(purpose)
, _blockSize(blockSize)
, _onBufferDestroyed(std::move(onBufferDestroyed))
{
}

VKBufferPool::~VKBufferPool()
{
    for (auto& block : _blocks)
        destroy(block);
}

bool VKBufferPool::create(Block& block, uint32_t size)
{
    const auto& vk = _context.vk();
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = _purpose == Purpose::DRAWING ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
        : _purpose == Purpose::STAGING        ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                                              : VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vk.CreateBuffer(_context.device(), &info, nullptr, &block.buffer) != VK_SUCCESS)
    {
        block.buffer = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements requirements;
    vk.GetBufferMemoryRequirements(_context.device(), block.buffer, &requirements);

    constexpr VkMemoryPropertyFlags VISIBLE = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, COHERENT = VISIBLE | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // Best first. The specification guarantees that there is one of type COHERENT.
    std::vector<VkMemoryPropertyFlags> choices{COHERENT};
    if (VKContext::testOptions().usesReadableMemory)
        choices.insert(choices.begin(), COHERENT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    else if (_purpose == Purpose::DRAWING)
        choices.insert(choices.begin(), COHERENT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (_purpose == Purpose::READBACK)
        choices.insert(choices.begin(), {COHERENT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VISIBLE | VK_MEMORY_PROPERTY_HOST_CACHED_BIT});
    for (const auto properties : choices)
    {
        const int type = _context.findMemoryType(requirements.memoryTypeBits, properties);
        if (type < 0)
            continue;
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = static_cast<uint32_t>(type);
        // Video memory the CPU can write to can be small, so the next choice is tried when it is full.
        if (vk.AllocateMemory(_context.device(), &allocation, nullptr, &block.memory) != VK_SUCCESS)
        {
            block.memory = VK_NULL_HANDLE;
            continue;
        }
        void* data = nullptr;
        if (vk.BindBufferMemory(_context.device(), block.buffer, block.memory, 0) == VK_SUCCESS && vk.MapMemory(_context.device(), block.memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS)
        {
            block.data = static_cast<uint8_t*>(data);
            block.size = size;
            block.unusedFrames = 0;
            block.isCoherent = (properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
            block.ranges = std::make_unique<RangeAllocator>(size);
            return true;
        }
        break; // A bound buffer cannot get other memory.
    }
    destroy(block);
    return false;
}

void VKBufferPool::destroy(Block& block)
{
    if (block.buffer)
        _context.vk().DestroyBuffer(_context.device(), block.buffer, nullptr);
    if (block.memory)
        _context.vk().FreeMemory(_context.device(), block.memory, nullptr); // Also ends the mapping.
    block = Block();
}

VKSlice VKBufferPool::allocate(uint32_t size, uint32_t alignment)
{
    constexpr uint32_t LARGEST = 1u << 30;
    if (size > LARGEST)
        return {};
    const auto take = [&](uint32_t index) {
        auto& block = _blocks[index];
        const uint32_t range = block.ranges ? block.ranges->allocate(size, alignment) : RangeAllocator::NONE;
        if (range == RangeAllocator::NONE)
            return VKSlice();
        const uint32_t offset = block.ranges->offsetOf(range);
        return VKSlice{block.buffer, offset, block.ranges->sizeOf(range), block.data + offset, index, range};
    };
    for (uint32_t i = 0; i < _blocks.size(); ++i)
        if (auto slice = take(i); slice.isValid())
            return slice;

    uint32_t index = 0;
    while (index < _blocks.size() && _blocks[index].buffer)
        ++index;
    if (index == _blocks.size())
        _blocks.emplace_back();
    const uint32_t needed = (size + std::max(alignment, RangeAllocator::GRANULARITY) + RangeAllocator::GRANULARITY - 1) / RangeAllocator::GRANULARITY * RangeAllocator::GRANULARITY;
    if (!create(_blocks[index], std::max(nextBlockSize(_blocks, _blockSize), needed)))
        return {};
    return take(index);
}

void VKBufferPool::free(const VKSlice& slice)
{
    if (slice.isValid())
        _blocks[slice.block].ranges->free(slice.range);
}

void VKBufferPool::invalidate(const VKSlice& slice)
{
    if (_blocks[slice.block].isCoherent)
        return;
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = _blocks[slice.block].memory;
    range.size = VK_WHOLE_SIZE;
    _context.vk().InvalidateMappedMemoryRanges(_context.device(), 1, &range);
}

void VKBufferPool::trim(bool everything)
{
    for (auto& block : _blocks)
    {
        if (!block.buffer)
            continue;
        block.unusedFrames = block.ranges->isEmpty() ? block.unusedFrames + 1 : 0;
        if (!block.unusedFrames || (!everything && block.unusedFrames <= UNUSED_BLOCK_LIMIT))
            continue;
        if (_onBufferDestroyed)
            _onBufferDestroyed(block.buffer);
        destroy(block);
    }
}

VKMemoryStatistics VKBufferPool::statistics() const
{
    VKMemoryStatistics result;
    for (const auto& block : _blocks)
    {
        result.allocatedBytes += block.size;
        result.usedBytes += block.ranges ? block.ranges->usedBytes() : 0;
    }
    return result;
}

VKImagePool::~VKImagePool()
{
    for (const auto& block : _blocks)
        if (block.memory)
            _context.vk().FreeMemory(_context.device(), block.memory, nullptr);
    for (const auto& single : _single)
        _context.vk().FreeMemory(_context.device(), single.first, nullptr);
}

VkDeviceMemory VKImagePool::allocateMemory(VkDeviceSize size, uint32_t type)
{
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize = size;
    info.memoryTypeIndex = type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (_context.vk().AllocateMemory(_context.device(), &info, nullptr, &memory) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    _statistics.allocatedBytes += size;
    return memory;
}

void VKImagePool::freeMemory(VkDeviceMemory memory, VkDeviceSize size)
{
    _context.vk().FreeMemory(_context.device(), memory, nullptr);
    _statistics.allocatedBytes -= size;
}

bool VKImagePool::allocate(VkImage image, VKImageMemory& memory)
{
    const auto& vk = _context.vk();
    VkMemoryRequirements requirements;
    vk.GetImageMemoryRequirements(_context.device(), image, &requirements);

    // Any other type is slower, but better than no image.
    for (const VkMemoryPropertyFlags properties : {VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), VkMemoryPropertyFlags(0)})
    {
        const int type = _context.findMemoryType(requirements.memoryTypeBits, properties);
        if (type < 0)
            continue;
        memory = VKImageMemory();
        memory.type = static_cast<uint32_t>(type);
        if (requirements.size <= BLOCK_SIZE / 4)
        {
            const auto take = [&](uint32_t index) {
                auto& block = _blocks[index];
                const uint32_t range = block.memory && block.type == memory.type ? block.ranges->allocate(static_cast<uint32_t>(requirements.size), static_cast<uint32_t>(requirements.alignment)) : RangeAllocator::NONE;
                if (range == RangeAllocator::NONE)
                    return false;
                memory.block = index;
                memory.range = range;
                memory.memory = block.memory;
                memory.offset = block.ranges->offsetOf(range);
                return true;
            };
            bool isFound = false;
            for (uint32_t i = 0; i < _blocks.size() && !isFound; ++i)
                isFound = take(i);
            if (!isFound)
            {
                uint32_t index = 0;
                while (index < _blocks.size() && _blocks[index].memory)
                    ++index;
                if (index == _blocks.size())
                    _blocks.emplace_back();
                const uint32_t size = std::max(nextBlockSize(_blocks, BLOCK_SIZE), static_cast<uint32_t>(requirements.size + requirements.alignment));
                if (const auto allocated = allocateMemory(size, memory.type))
                {
                    _blocks[index] = Block{allocated, size, memory.type, 0, std::make_unique<RangeAllocator>(size)};
                    isFound = take(index);
                }
            }
        }
        if (!memory.memory)
        {
            memory.memory = allocateMemory(requirements.size, memory.type);
            if (!memory.memory)
                continue;
            _single.push_back({memory.memory, requirements.size});
        }
        _statistics.usedBytes += memory.block != RangeAllocator::NONE ? _blocks[memory.block].ranges->sizeOf(memory.range) : requirements.size;
        if (vk.BindImageMemory(_context.device(), image, memory.memory, memory.offset) == VK_SUCCESS)
            return true;
        free(memory);
        return false;
    }
    return false;
}

void VKImagePool::free(const VKImageMemory& memory)
{
    if (!memory.memory)
        return;
    if (memory.block != RangeAllocator::NONE)
    {
        _statistics.usedBytes -= _blocks[memory.block].ranges->sizeOf(memory.range);
        _blocks[memory.block].ranges->free(memory.range);
        return;
    }
    const auto single = std::find_if(_single.begin(), _single.end(), [&memory](const auto& item) { return item.first == memory.memory; });
    _statistics.usedBytes -= single->second;
    freeMemory(single->first, single->second);
    _single.erase(single);
}

void VKImagePool::trim(bool everything)
{
    for (auto& block : _blocks)
    {
        if (!block.memory)
            continue;
        block.unusedFrames = block.ranges->isEmpty() ? block.unusedFrames + 1 : 0;
        if (!block.unusedFrames || (!everything && block.unusedFrames <= UNUSED_FRAME_LIMIT))
            continue;
        freeMemory(block.memory, block.size);
        block = Block();
    }
}

CC_BACKEND_END
