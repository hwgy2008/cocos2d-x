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

#include "Texture.h"
#include "Device.h"
#include "base/ccMacros.h"
#include "platform/CCPlatformMacros.h"
#include "thread/FrameScheduler.h"

#include <cstdlib>
#include <cstring>
CC_BACKEND_BEGIN

#define byte(n) ((n) * 8)
#define bit(n) (n)
namespace {
    // Uploads up to this size share the packet's memory. Bigger ones are freed right after the upload instead of
    // staying allocated until the packet is recycled.
constexpr std::size_t INLINE_UPLOAD_LIMIT = 16 * 1024;

bool isCompressedFormat(PixelFormat format)
{
    return (format >= PixelFormat::PVRTC4 && format <= PixelFormat::ATC_INTERPOLATED_ALPHA) || (format >= PixelFormat::ETC2_RGB && format <= PixelFormat::ASTC8x8);
}

uint8_t computeBitsPerElement(PixelFormat textureFormat)
{
    switch (textureFormat)
    {
        case PixelFormat::RGBA8888:
        case PixelFormat::BGRA8888:
            return byte(4);
        case PixelFormat::RGB888:
            return byte(3);
        case PixelFormat::RGBA4444:
            return byte(2);
        case PixelFormat::A8:
            return byte(1);
        case PixelFormat::I8:
            return byte(1);
        case PixelFormat::RGB565:
            return byte(2);
        case PixelFormat::RGB5A1:
            return byte(2);
        case PixelFormat::AI88:
            return byte(2);
        case PixelFormat::ETC:
            return bit(4);
        case PixelFormat::ATC_RGB:
            return bit(4);
        case PixelFormat::ATC_EXPLICIT_ALPHA:
            return byte(1);
        case PixelFormat::ATC_INTERPOLATED_ALPHA:
            return byte(1);
        case PixelFormat::PVRTC2:
            return bit(2);
        case PixelFormat::PVRTC2A:
            return bit(2);
        case PixelFormat::PVRTC4:
            return bit(4);
        case PixelFormat::PVRTC4A:
            return bit(4);
        case PixelFormat::S3TC_DXT1:
            return bit(4);
        case PixelFormat::ETC2_RGB:
            return bit(4);
        case PixelFormat::ETC2_RGBA:
        case PixelFormat::ASTC4x4:
            return byte(1);
        case PixelFormat::ASTC5x5: // Rounded. How big the data is comes with the image.
            return bit(5);
        case PixelFormat::ASTC6x6:
            return bit(4);
        case PixelFormat::ASTC8x8:
            return bit(2);
        case PixelFormat::S3TC_DXT3:
            return byte(1);
        case PixelFormat::S3TC_DXT5:
            return byte(1);
        case PixelFormat::MTL_BGR5A1:
            return byte(2);
        case PixelFormat::MTL_B5G6R5:
            return byte(2);
        case PixelFormat::MTL_ABGR4:
            return byte(2);
        case PixelFormat::D24S8:
#if (CC_TARGET_PLATFORM == CC_PLATFORM_IOS)
                //ios use MTLPixelFormatDepth32Float_Stencil8 as DepthStencil combined format, its 64 bits
            return byte(8);
#else
                //mac and opengl use Depth24_Stnicl8 combined format, its 32 bits
            return byte(4);
#endif
        default:
            return byte(0); //"textureFormat pixel size in bytes not defined!";
    }
    return 0;
}
}

namespace {
TextureBackend::SharedReadCallback withoutOwner(TextureBackend::ReadCallback callback)
{
    if (!callback)
        return nullptr;
    return [callback = std::move(callback)](const std::shared_ptr<void>& pixels, std::size_t width, std::size_t height) { callback(static_cast<const unsigned char*>(pixels.get()), width, height); };
}
}

TextureBackend::TextureBackend(const TextureDescriptor& descriptor)
: _descriptor(descriptor)
{
    updateTextureDescriptor(descriptor);
}

TextureBackend::~TextureBackend()
{
    if (auto device = this->device())
    {
        if (!_hasContent)
            device->changeUndefinedTextures(-1);
        device->destroy(_handle);
    }
}

void TextureBackend::updateTextureDescriptor(const TextureDescriptor& descriptor)
{
    _descriptor = descriptor;
    _bitsPerElement = computeBitsPerElement(descriptor.textureFormat);
    recordCreate();
}

void TextureBackend::recordCreate()
{
    // Texture2D starts with a placeholder description; there is nothing to create until it knows its format.
    if (_descriptor.textureFormat == PixelFormat::NONE || !_descriptor.width || !_descriptor.height)
        return;
    auto device = recordingDevice("create a texture");
    if (!device)
        return;
    if (!_handle.isValid())
        _handle = device->allocateTextureHandle();
    if (auto command = device->scheduler().packet().push<CreateTextureCommand>())
    {
        command->texture = _handle;
        command->type = _descriptor.textureType;
        command->format = _descriptor.textureFormat;
        command->usage = _descriptor.textureUsage;
        command->width = _descriptor.width;
        command->height = _descriptor.height;
        command->bitsPerElement = _bitsPerElement;
        command->sampler = _descriptor.samplerDescriptor;
    }
    setHasContent(_descriptor.textureType != TextureType::TEXTURE_2D || isCompressedFormat(_descriptor.textureFormat));
}

void TextureBackend::setHasContent(bool hasContent)
{
    if (_hasContent == hasContent)
        return;
    _hasContent = hasContent;
    if (auto device = recordingDevice("update a texture"))
        device->changeUndefinedTextures(hasContent ? -1 : 1);
}

void TextureBackend::defineContent()
{
    // Set first: recording the upload asks for the content again.
    setHasContent(true);
    recordUpload({0, 0, 0, 0, _descriptor.width, _descriptor.height, true, false}, nullptr, bytesFor(_descriptor.width, _descriptor.height));
}

void TextureBackend::recordUpload(const Region& region, const void* data, std::size_t size, std::shared_ptr<void> owner)
{
    auto device = _handle.isValid() ? recordingDevice("update a texture") : nullptr;
    if (!device)
        return;
    auto& packet = device->scheduler().packet();

    const void* stored = data;
    int32_t payload = -1;
    if (data)
    {
        if (!owner && size <= INLINE_UPLOAD_LIMIT)
        {
            stored = packet.copyData(data, size);
        }
        else
        {
            if (!owner)
            {
                auto copy = std::malloc(size);
                if (copy)
                {
                    std::memcpy(copy, data, size);
                    owner.reset(copy, std::free);
                }
                stored = copy;
            }
            if (stored)
                payload = packet.addPayload({std::move(owner), size});
        }
        if (!stored)
        {
            CCLOGERROR("cocos2d: out of memory, a texture update of %d bytes is lost", static_cast<int>(size));
            return;
        }
    }

    auto command = packet.push<UploadTextureCommand>();
    if (!command)
        return;
    command->texture = _handle;
    command->data = stored;
    command->size = static_cast<uint32_t>(size);
    command->payload = payload;
    command->level = region.level;
    command->face = region.face;
    command->x = region.x;
    command->y = region.y;
    command->width = region.width;
    command->height = region.height;
    command->wholeLevel = region.wholeLevel;
    command->compressed = region.compressed;
    if (region.level > 0)
        _hasMipmaps = true;
    device->scheduler().enforceUploadBudget();
    // They were made of this content before the graphics context was lost.
    if (_restoresMipmaps && region.level == 0 && region.wholeLevel && data)
    {
        _restoresMipmaps = false;
        generateMipmaps();
    }
}

void TextureBackend::updateSamplerDescriptor(const SamplerDescriptor& sampler)
{
    auto merge = [](decltype(sampler.magFilter)& target, decltype(sampler.magFilter) value) { if (value != SamplerFilter::DONT_CARE) target = value; };
    auto mergeAddress = [](decltype(sampler.sAddressMode)& target, decltype(sampler.sAddressMode) value) { if (value != SamplerAddressMode::DONT_CARE) target = value; };
    auto& current = _descriptor.samplerDescriptor;
    merge(current.magFilter, sampler.magFilter);
    merge(current.minFilter, sampler.minFilter);
    mergeAddress(current.sAddressMode, sampler.sAddressMode);
    mergeAddress(current.tAddressMode, sampler.tAddressMode);

    auto device = _handle.isValid() ? recordingDevice("change a texture's sampler") : nullptr;
    if (!device)
        return;
    if (auto command = device->scheduler().packet().push<UpdateSamplerCommand>())
    {
        command->texture = _handle;
        command->sampler = sampler;
    }
}

void TextureBackend::generateMipmaps()
{
    if (TextureUsage::RENDER_TARGET == _descriptor.textureUsage || _hasMipmaps)
        return;
    auto device = _handle.isValid() ? recordingDevice("generate mipmaps") : nullptr;
    if (!device)
        return;
    ensureContent();
    if (auto command = device->scheduler().packet().push<GenerateMipmapsCommand>())
        command->texture = _handle;
    _hasMipmaps = _hasGeneratedMipmaps = true;
}

void TextureBackend::setContentSource(std::function<void()> source)
{
    _contentSource = source ? std::make_unique<std::function<void()>>(std::move(source)) : nullptr;
}

void TextureBackend::getSharedBytes(std::size_t x, std::size_t y, std::size_t width, std::size_t height, bool flipImage, SharedReadCallback callback, bool wait)
{
    auto result = std::make_shared<ReadbackResult>();
    auto device = _handle.isValid() ? recordingDevice("read a texture") : nullptr;
    uint64_t serial = 0;
    if (device)
    {
        ensureContent();
        auto& packet = device->scheduler().packet();
        serial = packet.serial;
        if (auto command = packet.push<ReadTextureCommand>())
        {
            command->texture = _handle;
            command->x = static_cast<uint32_t>(x);
            command->y = static_cast<uint32_t>(y);
            command->width = static_cast<uint32_t>(width);
            command->height = static_cast<uint32_t>(height);
            command->flip = flipImage;
            command->result = result.get();
        }
        if (!wait)
            result->callback = std::move(callback);
        packet.addReadback(result);
        if (!wait)
            return;
        device->scheduler().waitFor(serial);
    }
    if (callback)
        callback(result->pixels, result->width, result->height);
}

void TextureBackend::getBytes(std::size_t x, std::size_t y, std::size_t width, std::size_t height, bool flipImage, ReadCallback callback)
{
    getSharedBytes(x, y, width, height, flipImage, withoutOwner(std::move(callback)), true);
}

void TextureBackend::getBytesAsync(std::size_t x, std::size_t y, std::size_t width, std::size_t height, bool flipImage, ReadCallback callback)
{
    getSharedBytes(x, y, width, height, flipImage, withoutOwner(std::move(callback)), false);
}

void TextureBackend::restoreAfterContextLoss()
{
    if (!_handle.isValid())
        return;
    _restoresMipmaps = _hasGeneratedMipmaps;
    _hasMipmaps = _hasGeneratedMipmaps = false;
    recordCreate();
    // The content of all others is known to VolatileTextureMgr, or only to the game.
    if (_contentSource)
        (*_contentSource)();
}

void Texture2DBackend::beginLevel(std::size_t width, std::size_t height, std::size_t level)
{
    if (level > 0)
        return;
    if (_descriptor.width != width || _descriptor.height != height)
    {
        _descriptor.width = static_cast<uint32_t>(width);
        _descriptor.height = static_cast<uint32_t>(height);
        recordCreate();
    }
    setHasContent(true);
}

void Texture2DBackend::updateData(uint8_t* data, std::size_t width, std::size_t height, std::size_t level)
{
    beginLevel(width, height, level);
    recordUpload({static_cast<uint32_t>(level), 0, 0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height), true, false}, data, bytesFor(width, height));
}

void Texture2DBackend::reserveData(std::size_t width, std::size_t height)
{
    beginLevel(width, height, 0);
    recordUpload({0, 0, 0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height), true, false}, nullptr, 0);
}

void Texture2DBackend::updateSharedData(std::shared_ptr<void> data, std::size_t width, std::size_t height, std::size_t level)
{
    beginLevel(width, height, level);
    recordUpload({static_cast<uint32_t>(level), 0, 0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height), true, false}, data.get(), bytesFor(width, height), data);
}

void Texture2DBackend::updateCompressedData(uint8_t* data, std::size_t width, std::size_t height, std::size_t dataLen, std::size_t level)
{
    beginLevel(width, height, level);
    recordUpload({static_cast<uint32_t>(level), 0, 0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height), true, true}, data, dataLen);
}

void Texture2DBackend::updateSharedCompressedData(std::shared_ptr<void> data, std::size_t width, std::size_t height, std::size_t dataLen, std::size_t level)
{
    beginLevel(width, height, level);
    recordUpload({static_cast<uint32_t>(level), 0, 0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height), true, true}, data.get(), dataLen, data);
}

void Texture2DBackend::updateSubData(std::size_t xoffset, std::size_t yoffset, std::size_t width, std::size_t height, std::size_t level, uint8_t* data)
{
    ensureContent();
    recordUpload({static_cast<uint32_t>(level), 0, static_cast<uint32_t>(xoffset), static_cast<uint32_t>(yoffset), static_cast<uint32_t>(width), static_cast<uint32_t>(height), false, false}, data, bytesFor(width, height));
}

void Texture2DBackend::updateSharedSubData(std::shared_ptr<void> data, std::size_t xoffset, std::size_t yoffset, std::size_t width, std::size_t height, std::size_t level)
{
    ensureContent();
    recordUpload({static_cast<uint32_t>(level), 0, static_cast<uint32_t>(xoffset), static_cast<uint32_t>(yoffset), static_cast<uint32_t>(width), static_cast<uint32_t>(height), false, false}, data.get(), bytesFor(width, height), data);
}

void Texture2DBackend::updateCompressedSubData(std::size_t xoffset, std::size_t yoffset, std::size_t width, std::size_t height, std::size_t dataLen, std::size_t level, uint8_t* data)
{
    recordUpload({static_cast<uint32_t>(level), 0, static_cast<uint32_t>(xoffset), static_cast<uint32_t>(yoffset), static_cast<uint32_t>(width), static_cast<uint32_t>(height), false, true}, data, dataLen);
}

void TextureCubemapBackend::updateFaceData(TextureCubeFace side, void* data)
{
    recordUpload({0, static_cast<uint32_t>(side), 0, 0, _descriptor.width, _descriptor.height, true, false}, data, bytesFor(_descriptor.width, _descriptor.height));
}

void TextureCubemapBackend::updateSharedFaceData(TextureCubeFace side, std::shared_ptr<void> data)
{
    recordUpload({0, static_cast<uint32_t>(side), 0, 0, _descriptor.width, _descriptor.height, true, false}, data.get(), bytesFor(_descriptor.width, _descriptor.height), data);
}

std::string TextureBackend::describe() const
{
    return "texture of " + std::to_string(_descriptor.width) + "x" + std::to_string(_descriptor.height) + " in format " + std::to_string(static_cast<int>(_descriptor.textureFormat));
}

CC_BACKEND_END
