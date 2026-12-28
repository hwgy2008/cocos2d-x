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

#include "CommandRules.h"

#include <algorithm>
#include <bit>

CC_BACKEND_BEGIN

namespace rules {

PixelLayout pixelLayout(PixelFormat format)
{
    switch (format)
    {
        case PixelFormat::BGRA8888:
        case PixelFormat::RGBA8888:
            return {1, 1, 1, 1, 4};
        case PixelFormat::D24S8:
            return {1, 1, 1, 1, 4, true};
        case PixelFormat::RGB888:
            return {1, 1, 1, 1, 3};
        case PixelFormat::RGB565:
        case PixelFormat::AI88:
        case PixelFormat::RGBA4444:
        case PixelFormat::RGB5A1:
        case PixelFormat::MTL_B5G6R5:
        case PixelFormat::MTL_BGR5A1:
        case PixelFormat::MTL_ABGR4:
            return {1, 1, 1, 1, 2};
        case PixelFormat::A8:
        case PixelFormat::I8:
            return {1, 1, 1, 1, 1};
        case PixelFormat::PVRTC4:
        case PixelFormat::PVRTC4A:
            return {4, 4, 2, 2, 8};
        case PixelFormat::PVRTC2:
        case PixelFormat::PVRTC2A:
            return {8, 4, 2, 2, 8};
        case PixelFormat::ETC:
        case PixelFormat::ETC2_RGB:
        case PixelFormat::S3TC_DXT1:
        case PixelFormat::ATC_RGB:
            return {4, 4, 1, 1, 8};
        case PixelFormat::ETC2_RGBA:
        case PixelFormat::S3TC_DXT3:
        case PixelFormat::S3TC_DXT5:
        case PixelFormat::ATC_EXPLICIT_ALPHA:
        case PixelFormat::ATC_INTERPOLATED_ALPHA:
        case PixelFormat::ASTC4x4:
            return {4, 4, 1, 1, 16};
        case PixelFormat::ASTC5x5:
            return {5, 5, 1, 1, 16};
        case PixelFormat::ASTC6x6:
            return {6, 6, 1, 1, 16};
        case PixelFormat::ASTC8x8:
            return {8, 8, 1, 1, 16};
        default:
            return {};
    }
}

uint64_t imageBytes(PixelFormat format, uint32_t width, uint32_t height)
{
    const auto layout = pixelLayout(format);
    if (!layout.bytesPerBlock || !width || !height)
        return 0;
    const auto blocks = [](uint32_t pixels, uint32_t size, uint32_t least) { return std::max<uint64_t>((uint64_t(pixels) + size - 1) / size, least); };
    return blocks(width, layout.blockWidth, layout.minBlocksX) * blocks(height, layout.blockHeight, layout.minBlocksY) * layout.bytesPerBlock;
}

uint32_t levelCount(uint32_t width, uint32_t height)
{
    return static_cast<uint32_t>(std::bit_width(std::max(width, height)));
}

static uint32_t vertexFormatBytes(VertexFormat format)
{
    switch (format)
    {
        case VertexFormat::FLOAT4:
        case VertexFormat::INT4:
            return 16;
        case VertexFormat::FLOAT3:
        case VertexFormat::INT3:
            return 12;
        case VertexFormat::FLOAT2:
        case VertexFormat::INT2:
        case VertexFormat::USHORT4:
            return 8;
        default:
            return 4;
    }
}

uint32_t vertexBytes(const VertexLayoutData& layout)
{
    uint32_t end = 0;
    for (uint32_t i = 0; i < layout.attributeCount; ++i)
        end = std::max(end, layout.attributes[i].offset + vertexFormatBytes(layout.attributes[i].format));
    return end;
}

uint32_t vertexCount(const VertexLayoutData& layout, uint32_t bufferSize)
{
    const uint32_t bytes = vertexBytes(layout);
    if (bufferSize < bytes)
        return 0;
    return layout.stride ? (bufferSize - bytes) / layout.stride + 1 : UINT32_MAX; // Without a stride all of them are the first one.
}

} // namespace rules

CC_BACKEND_END
