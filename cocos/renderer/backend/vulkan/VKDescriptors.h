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

#include "VKPipelines.h"

#include <span>

CC_BACKEND_BEGIN

/** A texture as shaders see it. */
struct VKSampledImage
{
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    bool operator==(const VKSampledImage& other) const { return view == other.view && sampler == other.sampler; }
};

/** Which textures a program has. The entry is the size of the array, 1 for a single one. */
using VKTextureLayout = std::vector<uint32_t>;

/**
 * Connects buffers and textures to shaders. Set 0 is the uniform buffer, set 1 the textures. Sets are kept and found again
 * by their content, because most draws use the same few combinations of textures.
 */
class VKDescriptors
{
public:
    static constexpr uint32_t MAX_TEXTURES = 32; ///< Of one program.

    explicit VKDescriptors(VKContext& context)
    : _context(context)
    {
    }
    ~VKDescriptors() { destroy(); }

    bool create();
    void destroy();

    struct Layout
    {
        VKTextureLayout textures;
        uint32_t textureCount = 0; ///< Of all arrays together.
        VkDescriptorSetLayout set = VK_NULL_HANDLE;
        VkPipelineLayout pipeline = VK_NULL_HANDLE;
    };
    /** nullptr if it cannot be created. Stays valid until destroy(). */
    const Layout* layout(const VKTextureLayout& textures);

    /** The set for a uniform buffer. It is used with offsets that are multiples of the alignment. */
    VkDescriptorSet uniforms(VkBuffer buffer, uint64_t serial);
    /** Bytes that have to follow an offset in the buffer. */
    uint32_t uniformRange() const { return _uniformRange; }
    /** @param images One for every texture of the layout, all valid. */
    VkDescriptorSet textures(const Layout& layout, std::span<const VKSampledImage> images, uint64_t serial);
    VkSampler sampler(const SamplerDescriptor& descriptor, bool hasMipmaps);

    /** The view or buffer goes away. Sets that contain it are used for something else once `serial` is finished. */
    void retireView(VkImageView view, uint64_t serial);
    void retireBuffer(VkBuffer buffer, uint64_t serial);
    /** Call once per submission. Also forgets sets that were not used for a while. */
    void collect(uint64_t completed);

    std::size_t setCount() const { return _textureSets.size() + _uniformSets.size(); }

private:
    static constexpr uint32_t SETS_PER_POOL = 64;
    static constexpr uint64_t UNUSED_LIMIT = 240; ///< Submissions after which a set is used for something else.

    struct TextureSet
    {
        const Layout* layout;
        std::vector<VKSampledImage> images;
        VkDescriptorSet set;
        uint64_t lastUsed;
    };
    struct UniformSet
    {
        VkBuffer buffer;
        VkDescriptorSet set;
        uint64_t lastUsed;
    };
    struct FreeSet
    {
        VkDescriptorSetLayout layout;
        VkDescriptorSet set;
    };

    static std::size_t hash(const Layout& layout, std::span<const VKSampledImage> images);
    VkDescriptorSet allocate(VkDescriptorSetLayout layout);

    VKContext& _context;
    std::vector<std::unique_ptr<Layout>> _layouts;
    VkDescriptorSetLayout _uniformLayout = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> _pools;
    uint32_t _setsLeft = 0; ///< In the last pool.
    std::unordered_multimap<std::size_t, TextureSet> _textureSets; ///< By hash.
    std::vector<UniformSet> _uniformSets;
    std::vector<FreeSet> _freeSets;
    VKRetired<FreeSet> _retiredSets;
    std::unordered_map<uint32_t, VkSampler> _samplers; ///< By their properties.
    uint32_t _uniformRange = 0;
    uint64_t _lastSweep = 0;
};

CC_BACKEND_END
