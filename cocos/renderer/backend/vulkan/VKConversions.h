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

#include "VKContext.h"
#include "renderer/backend/Types.h"

#include <vector>

CC_BACKEND_BEGIN

VkCompareOp toVK(CompareFunction function);
VkStencilOp toVK(StencilOperation operation);
VkBlendOp toVK(BlendOperation operation);
/** Color and alpha differ for constant factors only, which are always (0, 0, 0, 0) as in OpenGL. */
VkBlendFactor toVK(BlendFactor factor);
VkPrimitiveTopology toVK(PrimitiveType primitive);
VkSamplerAddressMode toVK(SamplerAddressMode mode);
/** The attribute arrives in the shader as floating point values, whatever its format is. VK_FORMAT_UNDEFINED if there is none. */
VkFormat toVK(VertexFormat format, bool isNormalized);

/** How a pixel format of the engine is stored. */
struct VKPixelFormat
{
    VkFormat format = VK_FORMAT_UNDEFINED; ///< VK_FORMAT_UNDEFINED if the device does not support it.
    VkComponentMapping swizzle{};          ///< Gives shaders what they would get from OpenGL.
    uint32_t blockSize = 1;                ///< Width and height of a compressed block, 1 for others.
    uint32_t bytesPerBlock = 0;            ///< In the image.
    enum class Conversion
    {
        NONE,
        RGB888,   ///< To RGBA8888, like the next two.
        RGBA4444,
        RGB565,
        RGB5A1    ///< To A1RGB5, which every device supports.
    } conversion = Conversion::NONE;
    bool hasAlpha = true;                  ///< False if it reads as 1 and cannot be written.
    bool isDepth = false;

    bool isCompressed() const { return blockSize > 1; }
    uint32_t imageBytes(uint32_t width, uint32_t height) const { return blocks(width) * blocks(height) * bytesPerBlock; }

private:
    uint32_t blocks(uint32_t pixels) const { return (pixels + blockSize - 1) / blockSize; }
};

VKPixelFormat describePixelFormat(PixelFormat format, const VKContext& context);

/** Writes pixels of the game the way the image stores them. */
void convertPixels(const VKPixelFormat& format, const uint8_t* source, uint8_t* target, uint32_t pixelCount);
/** Converts one row of an image to RGBA8888 as glReadPixels does. False if the format cannot be read. */
bool readPixels(VkFormat format, const VkComponentMapping& swizzle, const uint8_t* source, uint8_t* target, uint32_t pixelCount);
/** Bytes of a pixel that readPixels() reads, 0 if the format cannot be read. */
uint32_t bytesPerReadPixel(VkFormat format);

/** Moves the values of uniforms from where OpenGL has them, one after the other, to where std140 wants them. */
struct UniformCopy
{
    uint32_t source, target, size;
};

struct UniformShape
{
    uint32_t columns; ///< Of a matrix, otherwise 1.
    uint32_t rows;
    uint32_t count;   ///< Elements of an array, otherwise 1.
    bool isArray;
};
/** Appends the copies for one uniform and joins them with the last one if possible. Returns the bytes it takes in the source. */
uint32_t appendUniformCopies(const UniformShape& shape, uint32_t source, uint32_t target, std::vector<UniformCopy>& copies);

CC_BACKEND_END
