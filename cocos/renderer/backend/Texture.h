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
#include "DeviceResource.h"
#include "Handle.h"
#include "Types.h"
#include "base/CCRef.h"

#include <functional>
#include <memory>

CC_BACKEND_BEGIN
/**
 * @addtogroup _backend
 * @{
 */

/**
 * Store texture description.
 */
struct TextureDescriptor
{
    TextureType textureType = TextureType::TEXTURE_2D;
    PixelFormat textureFormat = PixelFormat::RGBA8888;
    TextureUsage textureUsage = TextureUsage::READ;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    SamplerDescriptor samplerDescriptor;
};

/**
 * A base texture
 */
class CC_DLL TextureBackend : public Ref, private DeviceResource
{
public:
    /// Receives RGBA pixels, 4 bytes each, row by row. nullptr and a size of 0 when reading failed.
    using ReadCallback = std::function<void(const unsigned char*, std::size_t, std::size_t)>;
    /// The same, but the pixels stay as long as somebody keeps the pointer.
    using SharedReadCallback = std::function<void(const std::shared_ptr<void>&, std::size_t, std::size_t)>;

    /**
     * Update sampler
     * @param sampler Specifies the sampler descriptor.
     */
    void updateSamplerDescriptor(const SamplerDescriptor& sampler);

    /**
     * Read a block of pixels from the drawable texture. Waits for the GPU; prefer getBytesAsync in every-frame code.
     * @param x,y Specify the window coordinates of the first pixel that is read from the drawable texture. This location is the lower left corner of a rectangular block of pixels.
     * @param width,height Specify the dimensions of the pixel rectangle. width and height of one correspond to a single pixel.
     * @param flipImage Specifies if needs to flip the image.
     * @param callback Called once on the main thread before this function returns.
     */
    void getBytes(std::size_t x, std::size_t y, std::size_t width, std::size_t height, bool flipImage, ReadCallback callback);

    /**
     * Read a block of pixels without waiting. Parameters are those of getBytes.
     * @param callback Called once on the main thread at the start of a later frame.
     */
    void getBytesAsync(std::size_t x, std::size_t y, std::size_t width, std::size_t height, bool flipImage, ReadCallback callback);

    /**
     * Read a block of pixels that the callback can keep without a copy. Parameters are those of getBytes.
     * @param wait Whether to wait like getBytes, or not, like getBytesAsync.
     */
    void getSharedBytes(std::size_t x, std::size_t y, std::size_t width, std::size_t height, bool flipImage, SharedReadCallback callback, bool wait);

    /// Generate mipmaps.
    void generateMipmaps();

    /**
     * Update texture description. The content becomes undefined and reads as zero until it is updated.
     * @param descriptor Specifies texture and sampler descriptor.
     */
    void updateTextureDescriptor(const TextureDescriptor& descriptor);

    /**
     * Get texture format.
     * @return Texture format.
     */
    inline PixelFormat getTextureFormat() const { return _descriptor.textureFormat; }

    /**
     * Get texture usage. Symbolic constant can be READ, WRITE or RENDER_TARGET.
     * @return Texture usage.
     */
    inline TextureUsage getTextureUsage() const { return _descriptor.textureUsage; }

    /**
     * Get texture type. Symbolic constant value can be either TEXTURE_2D or TEXTURE_CUBE.
     * @return Texture type.
     */
    inline TextureType getTextureType() const { return _descriptor.textureType; }

    /**
     * Check if mipmap had generated before.
     * @return true if the mipmap has always generated before, otherwise false.
     */
    inline bool hasMipmaps() const { return _hasMipmaps; }

    /**
     * Sets what uploads the content again after the graphics context was lost, for textures the engine fills itself. Its
     * owner has to take it back before it is destroyed, by passing nullptr.
     */
    void setContentSource(std::function<void()> source);

    /// False until the first update, and again after the graphics context was lost.
    bool hasContent() const { return _hasContent; }

    /// Names the texture in recorded commands.
    TextureHandle getHandle() const { return _handle; }

    /// Gives a texture that was never updated defined content. Called before every use by a draw or a pass.
    void ensureContent()
    {
        if (!_hasContent)
            defineContent();
    }

protected:
    /**
     * @param descriptor Specifies the texture descirptor.
     */
    explicit TextureBackend(const TextureDescriptor& descriptor);
    virtual ~TextureBackend();

    struct Region
    {
        uint32_t level, face, x, y, width, height;
        bool wholeLevel, compressed;
    };
    /// Copies `data` unless `owner` keeps it alive until the upload is done.
    void recordUpload(const Region& region, const void* data, std::size_t size, std::shared_ptr<void> owner = nullptr);
    std::size_t bytesFor(std::size_t width, std::size_t height) const { return width * height * _bitsPerElement / 8; }

    TextureDescriptor _descriptor;
    uint32_t _bitsPerElement = 0;
    bool _hasMipmaps = false;
    /// Marks whether the first level of a defined texture was ever written.
    void setHasContent(bool hasContent);

    void recordCreate();

private:
    void defineContent();
    void restoreAfterContextLoss() override;
    std::string describe() const override;

    TextureHandle _handle;
    bool _hasContent = true;
    bool _hasGeneratedMipmaps = false;
    bool _restoresMipmaps = false;
    std::unique_ptr<std::function<void()>> _contentSource; ///< Only few textures have one.
};

/**
 * A 2D texture.
 */
class CC_DLL Texture2DBackend : public TextureBackend
{
public:
    /**
     * Update a two-dimensional texture image
     * @param data Specifies a pointer to the image data in memory.
     * @param width Specifies the width of the texture image.
     * @param height Specifies the height of the texture image.
     * @param level Specifies the level-of-detail number. Level 0 is the base image level. Level n is the nth mipmap reduction image.
     */
    void updateData(uint8_t* data, std::size_t width, std::size_t height, std::size_t level);

    /**
     * Same as updateData without the copy. The data must not be changed any more.
     * The last reference can be released on any thread, so the deleter must not touch engine objects.
     */
    void updateSharedData(std::shared_ptr<void> data, std::size_t width, std::size_t height, std::size_t level);

    /** Defines the size of the texture and leaves its content undefined. All of it has to be updated before it is used. */
    void reserveData(std::size_t width, std::size_t height);

    /**
     * Update a two-dimensional texture image in a compressed format
     * @param data Specifies a pointer to the compressed image data in memory.
     * @param width Specifies the width of the texture image.
     * @param height Specifies the height of the texture image.
     * @param dataLen Specifies the totoal size of compressed image in bytes.
     * @param level Specifies the level-of-detail number. Level 0 is the base image level. Level n is the nth mipmap reduction image.
     */
    void updateCompressedData(uint8_t* data, std::size_t width, std::size_t height, std::size_t dataLen, std::size_t level);

    /** Same as updateCompressedData without the copy, see updateSharedData. */
    void updateSharedCompressedData(std::shared_ptr<void> data, std::size_t width, std::size_t height, std::size_t dataLen, std::size_t level);

    /**
     * Update a two-dimensional texture subimage
     * @param xoffset Specifies a texel offset in the x direction within the texture array.
     * @param yoffset Specifies a texel offset in the y direction within the texture array.
     * @param width Specifies the width of the texture subimage.
     * @param height Specifies the height of the texture subimage.
     * @param level Specifies the level-of-detail number. Level 0 is the base image level. Level n is the nth mipmap reduction image.
     * @param data Specifies a pointer to the image data in memory.
     */
    void updateSubData(std::size_t xoffset, std::size_t yoffset, std::size_t width, std::size_t height, std::size_t level, uint8_t* data);

    /** Same as updateSubData without the copy, see updateSharedData. */
    void updateSharedSubData(std::shared_ptr<void> data, std::size_t xoffset, std::size_t yoffset, std::size_t width, std::size_t height, std::size_t level);

    /**
     * Update a two-dimensional texture subimage in a compressed format
     * @param xoffset Specifies a texel offset in the x direction within the texture array.
     * @param yoffset Specifies a texel offset in the y direction within the texture array.
     * @param width Specifies the width of the texture subimage.
     * @param height Specifies the height of the texture subimage.
     * @param dataLen Specifies the totoal size of compressed subimage in bytes.
     * @param level Specifies the level-of-detail number. Level 0 is the base image level. Level n is the nth mipmap reduction image.
     * @param data Specifies a pointer to the compressed image data in memory.
     */
    void updateCompressedSubData(std::size_t xoffset, std::size_t yoffset, std::size_t width, std::size_t height, std::size_t dataLen, std::size_t level, uint8_t* data);

    /**
     * Get texture width.
     * @return Texture width.
     */
    inline std::size_t getWidth() const { return _descriptor.width; }

    /**
     * Get texture height.
     * @return Texture height.
     */
    inline std::size_t getHeight() const { return _descriptor.height; }

private:
    friend class Device;
    /// Before the content of a level is replaced. The first one says how big the texture is.
    void beginLevel(std::size_t width, std::size_t height, std::size_t level);
    explicit Texture2DBackend(const TextureDescriptor& descriptor)
    : TextureBackend(descriptor)
    {
    }
};

/**
 * A cubemap texture.
 */
class CC_DLL TextureCubemapBackend : public TextureBackend
{
public:
    /**
     * Update texutre cube data in give slice side.
     * @param side Specifies which slice texture of cube to be update.
     * @param data Specifies a pointer to the image data in memory.
     */
    void updateFaceData(TextureCubeFace side, void* data);

    /** Same as updateFaceData without the copy, see Texture2DBackend::updateSharedData. */
    void updateSharedFaceData(TextureCubeFace side, std::shared_ptr<void> data);

private:
    friend class Device;
    explicit TextureCubemapBackend(const TextureDescriptor& descriptor)
    : TextureBackend(descriptor)
    {
    }
};

//end of _backend group
/// @}
CC_BACKEND_END
