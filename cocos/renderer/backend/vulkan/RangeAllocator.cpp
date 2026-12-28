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
#include "RangeAllocator.h"

#include <bit>

CC_BACKEND_BEGIN

RangeAllocator::RangeAllocator(uint32_t size)
: _size(size / GRANULARITY * GRANULARITY)
{
    _lists.fill(NONE);
    if (!_size)
        return;
    _first = takeNode();
    _nodes[_first].size = _size;
    insertFree(_first);
}

/** Lists hold sizes from a value of 4 significant bits up to the next one. */
uint32_t RangeAllocator::listFor(uint32_t size)
{
    const uint32_t units = size / GRANULARITY;
    if (units < SECOND_COUNT)
        return units;
    const uint32_t exponent = static_cast<uint32_t>(std::bit_width(units)) - 1 - SECOND_BITS;
    return (exponent + 1) * SECOND_COUNT + (units >> exponent) - SECOND_COUNT;
}

uint32_t RangeAllocator::findFree(uint32_t size) const
{
    const uint32_t found = findList(size);
    if (found != NONE)
        return found;
    // Ranges of the same class can be big enough, too. That matters when a whole space is used for one allocation.
    const uint32_t list = listFor(size);
    for (uint32_t node = _lists[list]; node != NONE; node = _nodes[node].nextFree)
        if (_nodes[node].size >= size)
            return node;
    return NONE;
}

uint32_t RangeAllocator::findList(uint32_t size) const
{
    // Rounded up, so that every range of the list is big enough.
    const uint32_t units = size / GRANULARITY;
    if (units >= SECOND_COUNT)
        size += ((1u << (std::bit_width(units) - 1 - SECOND_BITS)) - 1) * GRANULARITY;
    const uint32_t list = listFor(size);
    uint32_t row = list / SECOND_COUNT;
    if (row >= FIRST_COUNT)
        return NONE;
    uint32_t mask = _secondMasks[row] & (~0u << (list % SECOND_COUNT));
    if (!mask)
    {
        const uint32_t rows = row + 1 < FIRST_COUNT ? _firstMask & (~0u << (row + 1)) : 0;
        if (!rows)
            return NONE;
        row = static_cast<uint32_t>(std::countr_zero(rows));
        mask = _secondMasks[row];
    }
    return _lists[row * SECOND_COUNT + static_cast<uint32_t>(std::countr_zero(mask))];
}

uint32_t RangeAllocator::takeNode()
{
    if (_unusedNodes.empty())
    {
        _nodes.emplace_back();
        return static_cast<uint32_t>(_nodes.size() - 1);
    }
    const uint32_t node = _unusedNodes.back();
    _unusedNodes.pop_back();
    _nodes[node] = Node();
    return node;
}

void RangeAllocator::insertFree(uint32_t node)
{
    const uint32_t list = listFor(_nodes[node].size);
    auto& item = _nodes[node];
    item.isFree = true;
    item.previousFree = NONE;
    item.nextFree = _lists[list];
    if (item.nextFree != NONE)
        _nodes[item.nextFree].previousFree = node;
    _lists[list] = node;
    _firstMask |= 1u << (list / SECOND_COUNT);
    _secondMasks[list / SECOND_COUNT] |= 1u << (list % SECOND_COUNT);
}

void RangeAllocator::removeFree(uint32_t node)
{
    const uint32_t list = listFor(_nodes[node].size);
    auto& item = _nodes[node];
    item.isFree = false;
    if (item.nextFree != NONE)
        _nodes[item.nextFree].previousFree = item.previousFree;
    if (item.previousFree != NONE)
    {
        _nodes[item.previousFree].nextFree = item.nextFree;
        return;
    }
    _lists[list] = item.nextFree;
    if (item.nextFree != NONE)
        return;
    auto& row = _secondMasks[list / SECOND_COUNT];
    row &= ~(1u << (list % SECOND_COUNT));
    if (!row)
        _firstMask &= ~(1u << (list / SECOND_COUNT));
}

uint32_t RangeAllocator::split(uint32_t node, uint32_t size)
{
    const uint32_t rest = takeNode(); // Can move the nodes, so no reference is taken before.
    auto& item = _nodes[node];
    auto& other = _nodes[rest];
    other.offset = item.offset + size;
    other.size = item.size - size;
    other.previous = node;
    other.next = item.next;
    if (other.next != NONE)
        _nodes[other.next].previous = rest;
    item.size = size;
    item.next = rest;
    return rest;
}

void RangeAllocator::mergeNext(uint32_t node)
{
    const uint32_t next = _nodes[node].next;
    _nodes[node].size += _nodes[next].size;
    _nodes[node].next = _nodes[next].next;
    if (_nodes[node].next != NONE)
        _nodes[_nodes[node].next].previous = node;
    _unusedNodes.push_back(next);
}

uint32_t RangeAllocator::allocate(uint32_t size, uint32_t alignment)
{
    if (size > _size || alignment > _size)
        return NONE;
    size = size ? (size + GRANULARITY - 1) / GRANULARITY * GRANULARITY : GRANULARITY;
    // Every range is aligned to the granularity already. For more, some space in front may have to be left out.
    const uint32_t margin = alignment > GRANULARITY ? alignment - GRANULARITY : 0;
    uint32_t node = findFree(size + margin);
    if (node == NONE)
        return NONE;
    removeFree(node);

    const uint32_t padding = margin ? ((_nodes[node].offset + alignment - 1) & ~(alignment - 1)) - _nodes[node].offset : 0;
    if (padding)
    {
        const uint32_t aligned = split(node, padding);
        insertFree(node); // Its other neighbor is not free, otherwise they would have been one.
        node = aligned;
    }
    if (_nodes[node].size > size)
        insertFree(split(node, size));
    _usedBytes += size;
    return node;
}

void RangeAllocator::free(uint32_t node)
{
    _usedBytes -= _nodes[node].size;
    const uint32_t next = _nodes[node].next, previous = _nodes[node].previous;
    if (next != NONE && _nodes[next].isFree)
    {
        removeFree(next);
        mergeNext(node);
    }
    if (previous != NONE && _nodes[previous].isFree)
    {
        removeFree(previous);
        mergeNext(previous);
        node = previous;
    }
    insertFree(node);
}

bool RangeAllocator::isConsistent() const
{
    uint32_t offset = 0, used = 0, freeCount = 0;
    bool wasFree = false;
    uint32_t previous = NONE;
    for (uint32_t node = _first; node != NONE; previous = node, node = _nodes[node].next)
    {
        const auto& item = _nodes[node];
        if (item.offset != offset || !item.size || item.previous != previous || (item.isFree && wasFree))
            return false;
        offset += item.size;
        used += item.isFree ? 0 : item.size;
        freeCount += item.isFree;
        wasFree = item.isFree;
    }
    for (uint32_t list = 0; list < _lists.size(); ++list)
    {
        const bool isMarked = (_secondMasks[list / SECOND_COUNT] >> (list % SECOND_COUNT)) & 1;
        if (isMarked != (_lists[list] != NONE))
            return false;
        for (uint32_t node = _lists[list]; node != NONE; node = _nodes[node].nextFree)
        {
            if (!_nodes[node].isFree || listFor(_nodes[node].size) != list || !freeCount)
                return false;
            --freeCount;
        }
    }
    return offset == _size && used == _usedBytes && freeCount == 0;
}

CC_BACKEND_END
