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
#include "VKConversions.h"

#include <cstring>

CC_BACKEND_BEGIN

VkCompareOp toVK(CompareFunction function)
{
    switch (function)
    {
        case CompareFunction::NEVER: return VK_COMPARE_OP_NEVER;
        case CompareFunction::LESS: return VK_COMPARE_OP_LESS;
        case CompareFunction::LESS_EQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
        case CompareFunction::GREATER: return VK_COMPARE_OP_GREATER;
        case CompareFunction::GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case CompareFunction::EQUAL: return VK_COMPARE_OP_EQUAL;
        case CompareFunction::NOT_EQUAL: return VK_COMPARE_OP_NOT_EQUAL;
        case CompareFunction::ALWAYS: return VK_COMPARE_OP_ALWAYS;
    }
    return VK_COMPARE_OP_ALWAYS;
}

VkStencilOp toVK(StencilOperation operation)
{
    switch (operation)
    {
        case StencilOperation::KEEP: return VK_STENCIL_OP_KEEP;
        case StencilOperation::ZERO: return VK_STENCIL_OP_ZERO;
        case StencilOperation::REPLACE: return VK_STENCIL_OP_REPLACE;
        case StencilOperation::INVERT: return VK_STENCIL_OP_INVERT;
        case StencilOperation::INCREMENT_WRAP: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case StencilOperation::DECREMENT_WRAP: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    }
    return VK_STENCIL_OP_KEEP;
}

VkBlendOp toVK(BlendOperation operation)
{
    switch (operation)
    {
        case BlendOperation::ADD: return VK_BLEND_OP_ADD;
        case BlendOperation::SUBTRACT: return VK_BLEND_OP_SUBTRACT;
        case BlendOperation::RESERVE_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    }
    return VK_BLEND_OP_ADD;
}

VkBlendFactor toVK(BlendFactor factor)
{
    switch (factor)
    {
        case BlendFactor::ZERO: return VK_BLEND_FACTOR_ZERO;
        case BlendFactor::ONE: return VK_BLEND_FACTOR_ONE;
        case BlendFactor::SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
        case BlendFactor::ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case BlendFactor::SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
        case BlendFactor::ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
        case BlendFactor::ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case BlendFactor::DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
        case BlendFactor::ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case BlendFactor::CONSTANT_ALPHA: return VK_BLEND_FACTOR_ZERO;
        case BlendFactor::ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE;
        case BlendFactor::SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        case BlendFactor::BLEND_CLOLOR: return VK_BLEND_FACTOR_ZERO;
    }
    return VK_BLEND_FACTOR_ONE;
}

VkPrimitiveTopology toVK(PrimitiveType primitive)
{
    switch (primitive)
    {
        case PrimitiveType::POINT: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case PrimitiveType::LINE: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case PrimitiveType::LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case PrimitiveType::TRIANGLE: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case PrimitiveType::TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    }
    return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

VkSamplerAddressMode toVK(SamplerAddressMode mode)
{
    return mode == SamplerAddressMode::REPEAT     ? VK_SAMPLER_ADDRESS_MODE_REPEAT
        : mode == SamplerAddressMode::MIRROR_REPEAT ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
                                                    : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
}

VkFormat toVK(VertexFormat format, bool isNormalized)
{
    switch (format)
    {
        case VertexFormat::FLOAT4: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case VertexFormat::FLOAT3: return VK_FORMAT_R32G32B32_SFLOAT;
        case VertexFormat::FLOAT2: return VK_FORMAT_R32G32_SFLOAT;
        case VertexFormat::FLOAT: return VK_FORMAT_R32_SFLOAT;
        case VertexFormat::UBYTE4: return isNormalized ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8G8B8A8_USCALED;
        case VertexFormat::USHORT4: return isNormalized ? VK_FORMAT_R16G16B16A16_UNORM : VK_FORMAT_R16G16B16A16_USCALED;
        case VertexFormat::USHORT2: return isNormalized ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R16G16_USCALED;
        default: return VK_FORMAT_UNDEFINED; // Vulkan does not convert 32-bit integers.
    }
}

VKPixelFormat describePixelFormat(PixelFormat format, const VKContext& context)
{
    constexpr VkComponentMapping IDENTITY{};
    constexpr VkComponentMapping WITHOUT_ALPHA{VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_ONE};
    using Conversion = VKPixelFormat::Conversion;

    const auto make = [&context](VkFormat format, uint32_t bytes, VkComponentMapping swizzle = {}, uint32_t blockSize = 1) {
        VKPixelFormat result;
        result.format = context.supportsFormat(format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ? format : VK_FORMAT_UNDEFINED;
        result.swizzle = swizzle;
        result.bytesPerBlock = bytes;
        result.blockSize = blockSize;
        return result;
    };
    // Rare formats are optional in Vulkan. RGBA8888 stores the same values.
    const auto makePacked = [&](VkFormat format, Conversion conversion, bool hasAlpha) {
        auto result = make(format, 2);
        if (!context.supportsFormat(format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT))
        {
            result = make(VK_FORMAT_R8G8B8A8_UNORM, 4, hasAlpha ? IDENTITY : WITHOUT_ALPHA);
            result.conversion = conversion;
        }
        result.hasAlpha = hasAlpha;
        return result;
    };

    switch (format)
    {
        case PixelFormat::RGBA8888: return make(VK_FORMAT_R8G8B8A8_UNORM, 4);
        case PixelFormat::BGRA8888: return make(VK_FORMAT_B8G8R8A8_UNORM, 4);
        case PixelFormat::RGB888:
        {
            auto result = make(VK_FORMAT_R8G8B8A8_UNORM, 4, WITHOUT_ALPHA);
            result.conversion = Conversion::RGB888;
            result.hasAlpha = false;
            return result;
        }
        case PixelFormat::A8: return make(VK_FORMAT_R8_UNORM, 1, {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_R});
        case PixelFormat::I8: return make(VK_FORMAT_R8_UNORM, 1, {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE});
        case PixelFormat::AI88: return make(VK_FORMAT_R8G8_UNORM, 2, {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G});
        case PixelFormat::RGB565: return makePacked(VK_FORMAT_R5G6B5_UNORM_PACK16, Conversion::RGB565, false);
        case PixelFormat::RGBA4444: return makePacked(VK_FORMAT_R4G4B4A4_UNORM_PACK16, Conversion::RGBA4444, true);
        case PixelFormat::RGB5A1:
        {
            auto result = make(VK_FORMAT_A1R5G5B5_UNORM_PACK16, 2);
            result.conversion = Conversion::RGB5A1;
            return result;
        }
        case PixelFormat::ETC:
        case PixelFormat::ETC2_RGB: return make(VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, 8, {}, 4);
        case PixelFormat::ETC2_RGBA: return make(VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, 16, {}, 4);
        case PixelFormat::S3TC_DXT1: return make(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, {}, 4);
        case PixelFormat::S3TC_DXT3: return make(VK_FORMAT_BC2_UNORM_BLOCK, 16, {}, 4);
        case PixelFormat::S3TC_DXT5: return make(VK_FORMAT_BC3_UNORM_BLOCK, 16, {}, 4);
        case PixelFormat::ASTC4x4: return make(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 16, {}, 4);
        case PixelFormat::ASTC5x5: return make(VK_FORMAT_ASTC_5x5_UNORM_BLOCK, 16, {}, 5);
        case PixelFormat::ASTC6x6: return make(VK_FORMAT_ASTC_6x6_UNORM_BLOCK, 16, {}, 6);
        case PixelFormat::ASTC8x8: return make(VK_FORMAT_ASTC_8x8_UNORM_BLOCK, 16, {}, 8);
        case PixelFormat::D24S8:
        {
            VKPixelFormat result;
            result.format = context.depthStencilFormat();
            result.swizzle = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE}; // As OpenGL shows depth.
            result.bytesPerBlock = 4;
            result.isDepth = true;
            return result;
        }
        default: return {};
    }
}

namespace {

/** A value of a few bits as one of eight, rounded to the nearest. */
uint8_t widen(uint32_t value, uint32_t bits)
{
    const uint32_t maximum = (1u << bits) - 1;
    return static_cast<uint8_t>(((value & maximum) * 255 + maximum / 2) / maximum);
}

/** Writes a pixel of 16 bits as RGBA8888. */
void unpack(VkFormat format, uint32_t value, uint8_t* target)
{
    if (format == VK_FORMAT_R4G4B4A4_UNORM_PACK16)
    {
        for (int i = 0; i < 4; ++i)
            target[i] = widen(value >> (12 - 4 * i), 4);
        return;
    }
    const bool hasAlpha = format == VK_FORMAT_A1R5G5B5_UNORM_PACK16;
    target[0] = widen(value >> (hasAlpha ? 10 : 11), 5);
    target[1] = hasAlpha ? widen(value >> 5, 5) : widen(value >> 5, 6);
    target[2] = widen(value, 5);
    target[3] = hasAlpha ? static_cast<uint8_t>((value >> 15) * 255) : 255;
}

uint32_t read16(const uint8_t* data)
{
    uint16_t value;
    std::memcpy(&value, data, sizeof(value));
    return value;
}

} // namespace

void convertPixels(const VKPixelFormat& format, const uint8_t* source, uint8_t* target, uint32_t pixelCount)
{
    using Conversion = VKPixelFormat::Conversion;
    if (format.conversion == Conversion::RGB888)
    {
        for (uint32_t i = 0; i < pixelCount; ++i, source += 3, target += 4)
        {
            target[0] = source[0];
            target[1] = source[1];
            target[2] = source[2];
            target[3] = 255;
        }
        return;
    }
    if (format.conversion == Conversion::RGB5A1)
    {
        for (uint32_t i = 0; i < pixelCount; ++i, source += 2, target += 2)
        {
            const auto value = read16(source);
            const auto moved = static_cast<uint16_t>(value >> 1 | value << 15);
            std::memcpy(target, &moved, sizeof(moved));
        }
        return;
    }
    const auto packed = format.conversion == Conversion::RGBA4444 ? VK_FORMAT_R4G4B4A4_UNORM_PACK16 : VK_FORMAT_R5G6B5_UNORM_PACK16;
    for (uint32_t i = 0; i < pixelCount; ++i, source += 2, target += 4)
        unpack(packed, read16(source), target);
}

uint32_t bytesPerReadPixel(VkFormat format)
{
    switch (format)
    {
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_UNORM: return 4;
        case VK_FORMAT_R5G6B5_UNORM_PACK16:
        case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
        case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
        case VK_FORMAT_R8G8_UNORM: return 2;
        case VK_FORMAT_R8_UNORM: return 1;
        default: return 0;
    }
}

bool readPixels(VkFormat format, const VkComponentMapping& swizzle, const uint8_t* source, uint8_t* target, uint32_t pixelCount)
{
    const uint32_t bytes = bytesPerReadPixel(format);
    if (!bytes)
        return false;
    const bool isPlain = swizzle.r == VK_COMPONENT_SWIZZLE_IDENTITY && swizzle.g == VK_COMPONENT_SWIZZLE_IDENTITY && swizzle.b == VK_COMPONENT_SWIZZLE_IDENTITY && swizzle.a == VK_COMPONENT_SWIZZLE_IDENTITY;
    if (format == VK_FORMAT_R8G8B8A8_UNORM && isPlain)
    {
        std::memcpy(target, source, std::size_t(pixelCount) * 4);
        return true;
    }
    for (uint32_t i = 0; i < pixelCount; ++i, source += bytes, target += 4)
    {
        uint8_t stored[4] = {source[0], 0, 0, 255};
        if (format == VK_FORMAT_R8G8B8A8_UNORM)
            std::memcpy(stored, source, 4);
        else if (format == VK_FORMAT_B8G8R8A8_UNORM)
            stored[0] = source[2], stored[1] = source[1], stored[2] = source[0], stored[3] = source[3];
        else if (format == VK_FORMAT_R8G8_UNORM)
            stored[1] = source[1];
        else if (bytes == 2)
            unpack(format, read16(source), stored);

        const VkComponentSwizzle from[4] = {swizzle.r, swizzle.g, swizzle.b, swizzle.a};
        for (int channel = 0; channel < 4; ++channel)
            target[channel] = from[channel] == VK_COMPONENT_SWIZZLE_IDENTITY ? stored[channel]
                : from[channel] == VK_COMPONENT_SWIZZLE_ZERO                 ? 0
                : from[channel] == VK_COMPONENT_SWIZZLE_ONE                  ? 255
                                                                             : stored[from[channel] - VK_COMPONENT_SWIZZLE_R];
    }
    return true;
}

uint32_t appendUniformCopies(const UniformShape& shape, uint32_t source, uint32_t target, std::vector<UniformCopy>& copies)
{
    // Every element of an array and every column of a matrix starts at a multiple of 16 bytes.
    const uint32_t bytes = shape.rows * 4, vectors = shape.columns * shape.count;
    const uint32_t stride = shape.isArray || shape.columns > 1 ? 16 : bytes;
    for (uint32_t i = 0; i < vectors; ++i)
    {
        const UniformCopy copy{source + i * bytes, target + i * stride, bytes};
        if (!copies.empty() && copies.back().source + copies.back().size == copy.source && copies.back().target + copies.back().size == copy.target)
            copies.back().size += bytes;
        else
            copies.push_back(copy);
    }
    return bytes * vectors;
}

CC_BACKEND_END
