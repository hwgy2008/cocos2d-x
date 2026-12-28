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

#include "renderer/backend/Macros.h"

#include <array>
#include <cstdint>
#include <vector>

CC_BACKEND_BEGIN

/**
 * Hands out ranges of a space, for example of a block of device memory, in constant time (two-level segregated fit).
 * Neighboring free ranges are always merged. It never touches the space itself.
 */
class RangeAllocator
{
public:
    static constexpr uint32_t GRANULARITY = 16; ///< Every range starts at and is a multiple of it.
    static constexpr uint32_t NONE = ~0u;

    /** @param size At most 2 GiB. The part beyond the last multiple of GRANULARITY is not used. */
    explicit RangeAllocator(uint32_t size);

    /** @param alignment A power of two. @return NONE if there is no range left that is big enough. */
    uint32_t allocate(uint32_t size, uint32_t alignment);
    void free(uint32_t range);
    uint32_t offsetOf(uint32_t range) const { return _nodes[range].offset; }
    uint32_t sizeOf(uint32_t range) const { return _nodes[range].size; }

    uint32_t usedBytes() const { return _usedBytes; }
    bool isEmpty() const { return _usedBytes == 0; }
    /** For tests: whether all ranges cover the space without a gap and the lists contain every free one. */
    bool isConsistent() const;

private:
    static constexpr uint32_t SECOND_BITS = 4, FIRST_COUNT = 32, SECOND_COUNT = 1u << SECOND_BITS;

    struct Node
    {
        uint32_t offset = 0, size = 0;
        uint32_t previous = NONE, next = NONE;         ///< Neighbors in the space.
        uint32_t previousFree = NONE, nextFree = NONE; ///< In the list of its size.
        bool isFree = false;
    };

    static uint32_t listFor(uint32_t size);
    uint32_t findFree(uint32_t size) const;
    uint32_t findList(uint32_t size) const;
    uint32_t takeNode();
    void insertFree(uint32_t node);
    void removeFree(uint32_t node);
    /** Makes the first `size` bytes a range of their own and returns the rest. */
    uint32_t split(uint32_t node, uint32_t size);
    void mergeNext(uint32_t node);

    std::vector<Node> _nodes;
    std::vector<uint32_t> _unusedNodes;
    std::array<uint32_t, FIRST_COUNT * SECOND_COUNT> _lists; ///< The first free range of every size class.
    uint32_t _firstMask = 0;                                  ///< Which rows of _lists are not empty.
    std::array<uint32_t, FIRST_COUNT> _secondMasks{};         ///< Which lists of a row are not empty.
    uint32_t _first = NONE;
    uint32_t _size = 0;
    uint32_t _usedBytes = 0;
};

CC_BACKEND_END
