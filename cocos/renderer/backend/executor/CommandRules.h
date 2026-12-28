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

#include "renderer/backend/stream/Commands.h"

#include <algorithm>

CC_BACKEND_BEGIN

/**
 * What the commands of a packet have to fulfil, for all graphics APIs. Nothing in here knows an executor, so it can be tested alone.
 * Sizes are computed with 64 bits, so they cannot overflow whatever a command says.
 */
namespace rules {

/** How the game stores the pixels of a format. */
struct PixelLayout
{
    uint32_t blockWidth = 1, blockHeight = 1; ///< Of compressed formats.
    uint32_t minBlocksX = 1, minBlocksY = 1;  ///< Small images take the space of this many.
    uint32_t bytesPerBlock = 0;               ///< 0 if the format is unknown.
    bool isDepth = false;

    bool isCompressed() const { return blockWidth > 1; }
};

PixelLayout pixelLayout(PixelFormat format);
/** Bytes the game has to provide for an image, 0 if the format is unknown. */
uint64_t imageBytes(PixelFormat format, uint32_t width, uint32_t height);

/** Levels a texture can have, the smallest one is a single pixel. */
uint32_t levelCount(uint32_t width, uint32_t height);
inline uint32_t levelSize(uint32_t size, uint32_t level)
{
    return level < 32 && (size >> level) ? size >> level : 1;
}

/** Whether a range lies inside of something with this size. */
inline bool isInside(uint32_t start, uint32_t length, uint32_t size)
{
    return start <= size && length <= size - start;
}

inline uint32_t indexBytes(IndexFormat format)
{
    return format == IndexFormat::U_SHORT ? 2 : 4;
}

/** Bytes of a vertex that are read. It can be more than the stride, if vertices overlap. */
uint32_t vertexBytes(const VertexLayoutData& layout);
/** Vertices a buffer has. The last one need not be followed by padding. */
uint32_t vertexCount(const VertexLayoutData& layout, uint32_t bufferSize);

/** A part of an attachment in whole pixels. */
struct PixelArea
{
    uint32_t left = 0, bottom = 0, width = 0, height = 0;
    bool isEmpty() const { return !width || !height; }
};
/** What of an attachment can be drawn to. Inline, because Windows has a macro with the name of its parameter in some files. */
inline PixelArea scissorArea(const DrawState& state, uint32_t width, uint32_t height)
{
    if (!state.scissorEnabled)
        return {0, 0, width, height};
    // Far more than any attachment has, and also what is not a number.
    const auto whole = [](float value) { return static_cast<int64_t>(value > -1e9f ? std::min(value, 1e9f) : -1e9f); };
    const auto range = [whole](float start, float length, uint32_t size) {
        const auto first = whole(start), end = first + whole(length);
        const auto from = std::clamp<int64_t>(first, 0, size);
        return std::pair(static_cast<uint32_t>(from), static_cast<uint32_t>(std::clamp<int64_t>(end, from, size) - from));
    };
    const auto [left, columns] = range(state.scissorX, state.scissorWidth, width);
    const auto [bottom, rows] = range(state.scissorY, state.scissorHeight, height);
    return {left, bottom, columns, rows};
}

} // namespace rules

CC_BACKEND_END
