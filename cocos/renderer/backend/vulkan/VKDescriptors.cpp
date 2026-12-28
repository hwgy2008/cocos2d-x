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
#include "VKDescriptors.h"

#include "VKConversions.h"

#include <algorithm>

CC_BACKEND_BEGIN

bool VKDescriptors::create()
{
    _uniformRange = std::min(_context.properties().limits.maxUniformBufferRange, 16u * 1024u); // What every device supports.
    VkDescriptorSetLayoutBinding binding{};
    binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.bindingCount = 1;
    info.pBindings = &binding;
    return created(_context.vk().CreateDescriptorSetLayout(_context.device(), &info, nullptr, &_uniformLayout), _uniformLayout) == VK_SUCCESS;
}

void VKDescriptors::destroy()
{
    const auto& vk = _context.vk();
    const auto device = _context.device();
    for (const auto pool : _pools)
        vk.DestroyDescriptorPool(device, pool, nullptr); // With all of its sets.
    for (const auto& layout : _layouts)
    {
        vk.DestroyPipelineLayout(device, layout->pipeline, nullptr);
        vk.DestroyDescriptorSetLayout(device, layout->set, nullptr);
    }
    if (_uniformLayout)
        vk.DestroyDescriptorSetLayout(device, _uniformLayout, nullptr);
    for (const auto& sampler : _samplers)
        vk.DestroySampler(device, sampler.second, nullptr);
    _pools.clear();
    _layouts.clear();
    _uniformLayout = VK_NULL_HANDLE;
    _samplers.clear();
    _textureSets.clear();
    _uniformSets.clear();
    _freeSets.clear();
    _retiredSets.clear();
    _setsLeft = 0;
}

const VKDescriptors::Layout* VKDescriptors::layout(const VKTextureLayout& textures)
{
    for (const auto& known : _layouts)
        if (known->textures == textures)
            return known.get();

    auto created = std::make_unique<Layout>();
    created->textures = textures;
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    for (const uint32_t count : textures)
    {
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = static_cast<uint32_t>(bindings.size());
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = count;
        binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings.push_back(binding);
        created->textureCount += count;
    }
    if (created->textureCount > MAX_TEXTURES)
        return nullptr;
    const auto& vk = _context.vk();
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.bindingCount = static_cast<uint32_t>(bindings.size());
    info.pBindings = bindings.data();
    if (vk.CreateDescriptorSetLayout(_context.device(), &info, nullptr, &created->set) != VK_SUCCESS)
        return nullptr;

    const VkDescriptorSetLayout sets[] = {_uniformLayout, created->set};
    const VkPushConstantRange flip{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 2 * sizeof(float)};
    VkPipelineLayoutCreateInfo pipeline{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipeline.setLayoutCount = 2;
    pipeline.pSetLayouts = sets;
    pipeline.pushConstantRangeCount = 1;
    pipeline.pPushConstantRanges = &flip;
    if (vk.CreatePipelineLayout(_context.device(), &pipeline, nullptr, &created->pipeline) != VK_SUCCESS)
    {
        vk.DestroyDescriptorSetLayout(_context.device(), created->set, nullptr);
        return nullptr;
    }
    _layouts.push_back(std::move(created));
    return _layouts.back().get();
}

VkDescriptorSet VKDescriptors::allocate(VkDescriptorSetLayout layout)
{
    const auto unused = std::find_if(_freeSets.begin(), _freeSets.end(), [layout](const FreeSet& item) { return item.layout == layout; });
    if (unused != _freeSets.end())
    {
        const auto set = unused->set;
        *unused = _freeSets.back();
        _freeSets.pop_back();
        return set;
    }
    const auto& vk = _context.vk();
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        if (!_setsLeft)
        {
            const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SETS_PER_POOL * 4}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, SETS_PER_POOL / 4}};
            VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            info.maxSets = SETS_PER_POOL;
            info.poolSizeCount = 2;
            info.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vk.CreateDescriptorPool(_context.device(), &info, nullptr, &pool) != VK_SUCCESS)
                return VK_NULL_HANDLE;
            _pools.push_back(pool);
            _setsLeft = SETS_PER_POOL;
        }
        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        info.descriptorPool = _pools.back();
        info.descriptorSetCount = 1;
        info.pSetLayouts = &layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (vk.AllocateDescriptorSets(_context.device(), &info, &set) == VK_SUCCESS)
        {
            --_setsLeft;
            return set;
        }
        _setsLeft = 0; // Sets with many textures use a pool up earlier.
    }
    return VK_NULL_HANDLE;
}

VkDescriptorSet VKDescriptors::uniforms(VkBuffer buffer, uint64_t serial)
{
    for (auto& known : _uniformSets)
    {
        if (known.buffer != buffer)
            continue;
        known.lastUsed = serial;
        return known.set;
    }
    const auto set = allocate(_uniformLayout);
    if (!set)
        return VK_NULL_HANDLE;
    const VkDescriptorBufferInfo part{buffer, 0, _uniformRange};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    write.pBufferInfo = &part;
    _context.vk().UpdateDescriptorSets(_context.device(), 1, &write, 0, nullptr);
    _uniformSets.push_back({buffer, set, serial});
    return set;
}

std::size_t VKDescriptors::hash(const Layout& layout, std::span<const VKSampledImage> images)
{
    uint64_t result = reinterpret_cast<uintptr_t>(&layout);
    const auto add = [&result](auto handle) {
        uint64_t number = 0;
        std::memcpy(&number, &handle, sizeof(handle));
        result = (result ^ number) * 0x9e3779b97f4a7c15ull;
        result ^= result >> 32;
    };
    for (const auto& image : images)
    {
        add(image.view);
        add(image.sampler);
    }
    return static_cast<std::size_t>(result);
}

VkDescriptorSet VKDescriptors::textures(const Layout& layout, std::span<const VKSampledImage> images, uint64_t serial)
{
    const auto key = hash(layout, images);
    const auto range = _textureSets.equal_range(key);
    for (auto item = range.first; item != range.second; ++item)
    {
        auto& known = item->second;
        if (known.layout != &layout || !std::equal(images.begin(), images.end(), known.images.begin(), known.images.end()))
            continue;
        known.lastUsed = serial;
        return known.set;
    }
    const auto set = allocate(layout.set);
    if (!set)
        return VK_NULL_HANDLE;

    VkDescriptorImageInfo infos[MAX_TEXTURES];
    for (std::size_t i = 0; i < images.size(); ++i)
        infos[i] = {images[i].sampler, images[i].view, images[i].layout};
    std::vector<VkWriteDescriptorSet> writes;
    uint32_t next = 0;
    for (const uint32_t count : layout.textures)
    {
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = static_cast<uint32_t>(writes.size());
        write.descriptorCount = count;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = infos + next;
        writes.push_back(write);
        next += count;
    }
    _context.vk().UpdateDescriptorSets(_context.device(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    _textureSets.emplace(key, TextureSet{&layout, {images.begin(), images.end()}, set, serial});
    return set;
}

VkSampler VKDescriptors::sampler(const SamplerDescriptor& descriptor, bool hasMipmaps)
{
    const uint32_t key = static_cast<uint32_t>(descriptor.magFilter) | static_cast<uint32_t>(descriptor.minFilter) << 4 | static_cast<uint32_t>(descriptor.sAddressMode) << 8 | static_cast<uint32_t>(descriptor.tAddressMode) << 12 | static_cast<uint32_t>(hasMipmaps) << 16;
    const auto known = _samplers.find(key);
    if (known != _samplers.end())
        return known->second;

    const auto filter = descriptor.minFilter;
    const bool isNearest = filter == SamplerFilter::NEAREST || filter == SamplerFilter::NEAREST_MIPMAP_NEAREST || filter == SamplerFilter::NEAREST_MIPMAP_LINEAR;
    const bool usesMipmaps = filter != SamplerFilter::NEAREST && filter != SamplerFilter::LINEAR;
    const bool blendsMipmaps = filter == SamplerFilter::NEAREST_MIPMAP_LINEAR || filter == SamplerFilter::LINEAR_MIPMAP_LINEAR;
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = descriptor.magFilter == SamplerFilter::NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    info.minFilter = isNearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    info.mipmapMode = blendsMipmaps ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = toVK(descriptor.sAddressMode);
    info.addressModeV = toVK(descriptor.tAddressMode);
    info.addressModeW = info.addressModeU; // Has no meaning for these images, but GPUs of Arm are slower if it differs.
    // The specification says to use 0.25 for filters that ignore mipmaps: it still tells minifying from magnifying. A limit
    // makes GPUs of Arm slower, and images without mipmaps do not need one.
    info.maxLod = usesMipmaps || !hasMipmaps ? VK_LOD_CLAMP_NONE : 0.25f;
    VkSampler sampler = VK_NULL_HANDLE;
    if (_context.vk().CreateSampler(_context.device(), &info, nullptr, &sampler) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    _samplers.emplace(key, sampler);
    return sampler;
}

void VKDescriptors::retireView(VkImageView view, uint64_t serial)
{
    std::erase_if(_textureSets, [&](const auto& item) {
        const auto& set = item.second;
        if (std::none_of(set.images.begin(), set.images.end(), [view](const VKSampledImage& image) { return image.view == view; }))
            return false;
        _retiredSets.add(serial, {set.layout->set, set.set});
        return true;
    });
}

void VKDescriptors::retireBuffer(VkBuffer buffer, uint64_t serial)
{
    std::erase_if(_uniformSets, [&](const UniformSet& item) {
        if (item.buffer != buffer)
            return false;
        _retiredSets.add(serial, {_uniformLayout, item.set});
        return true;
    });
}

void VKDescriptors::collect(uint64_t completed)
{
    _retiredSets.collect(completed, [this](const FreeSet& item) { _freeSets.push_back(item); });
    if (completed < _lastSweep + UNUSED_LIMIT / 4)
        return;
    _lastSweep = completed;
    std::erase_if(_textureSets, [&](const auto& item) {
        const auto& set = item.second;
        if (set.lastUsed + UNUSED_LIMIT > completed)
            return false;
        _freeSets.push_back({set.layout->set, set.set}); // Finished long ago.
        return true;
    });
}

CC_BACKEND_END
