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

#include "VKMemory.h"

#include <cstring>
#include <unordered_map>

CC_BACKEND_BEGIN

/** Hashes and compares structs that consist of 4-byte members only, so there is no padding with random content. */
template <typename Key>
struct VKKeyHash
{
    static_assert(std::is_trivially_copyable_v<Key> && sizeof(Key) % 4 == 0 && alignof(Key) == 4);
    std::size_t operator()(const Key& key) const
    {
        uint32_t words[sizeof(Key) / 4];
        std::memcpy(words, &key, sizeof(Key));
        uint64_t hash = 14695981039346656037ull;
        for (const uint32_t word : words)
            hash = (hash ^ word) * 1099511628211ull;
        return static_cast<std::size_t>(hash ^ hash >> 32);
    }
};
template <typename Key>
struct VKKeyEqual
{
    bool operator()(const Key& a, const Key& b) const { return std::memcmp(&a, &b, sizeof(Key)) == 0; }
};
template <typename Key, typename Value>
using VKKeyMap = std::unordered_map<Key, Value, VKKeyHash<Key>, VKKeyEqual<Key>>;

/** What pipelines and render passes have to agree on. */
struct VKPassFormat
{
    VkFormat color = VK_FORMAT_UNDEFINED; ///< VK_FORMAT_UNDEFINED if there is no such attachment.
    VkFormat depthStencil = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT; ///< More than one has a third attachment for the result.
};

struct VKPassKey
{
    VKPassFormat format;
    VkAttachmentLoadOp colorLoad, depthLoad, stencilLoad;
    VkImageLayout colorBefore, colorAfter;
    VkImageLayout depthStencilBefore, depthStencilAfter;
};

struct VKFramebufferKey
{
    // Handles as numbers, because they are pointers on some platforms.
    uint32_t views[3][2];
    uint32_t width, height;
};

/** Everything a pipeline is made for. Members that have no effect are 0, so equal pipelines have equal keys. */
struct VKPipelineKey
{
    uint32_t program;
    uint32_t layout; ///< VertexLayoutData::id
    VKPassFormat pass;
    PrimitiveType primitive;
    VkCullModeFlags cull;
    VkFrontFace frontFace;
    uint32_t blends;
    uint32_t writeMask;
    BlendOperation rgbOperation, alphaOperation;
    BlendFactor sourceRGB, destinationRGB, sourceAlpha, destinationAlpha;
    uint32_t testsDepth, writesDepth;
    CompareFunction depthCompare;
    uint32_t testsStencil;
    struct Stencil
    {
        StencilOperation fail, depthFail, pass;
        CompareFunction compare;
    } front, back;
};

/** The parts of a program that a pipeline needs. */
struct VKProgramStages
{
    uint32_t id = 0;
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::vector<uint32_t> locations; ///< Attributes the vertex shader reads, one entry for every location.
};

/** Creates and keeps render passes, framebuffers and pipelines. */
class VKPipelines
{
public:
    /** The binding of a buffer that contains (0, 0, 0, 1) for attributes the vertices do not have. */
    static constexpr uint32_t DEFAULTS_BINDING = 1;

    explicit VKPipelines(VKContext& context)
    : _context(context)
    {
    }
    ~VKPipelines() { destroy(); }

    /** @param cachePath Where compiled pipelines are kept for the next start, empty to not keep them. */
    bool create(const std::string& cachePath);
    void destroy();

    VkRenderPass renderPass(const VKPassKey& key);
    VkFramebuffer framebuffer(const VKFramebufferKey& key, const VKPassFormat& format);
    static void setView(VKFramebufferKey& key, uint32_t index, VkImageView view);
    /** Returns VK_NULL_HANDLE if the driver cannot create it. That is remembered and not tried again. */
    VkPipeline pipeline(const VKPipelineKey& key, const VKProgramStages& program, const VertexLayoutData* layout);

    /** Forgets what was made for a view or program. It is destroyed once `serial` is finished. */
    void retireView(VkImageView view, uint64_t serial);
    void retireProgram(uint32_t program, uint64_t serial);
    void collect(uint64_t completed);

    /** Whether shaders for vertices read textures. Pipelines and passes made before are of no use then. */
    void setReadsTexturesInVertexShaders();
    bool readsTexturesInVertexShaders() const { return _readsTexturesInVertexShaders; }

    /** Writes the compiled pipelines to the disk if there are new ones. */
    void save();

    struct Statistics
    {
        uint32_t pipelines = 0, renderPasses = 0, framebuffers = 0;
        uint32_t created = 0;              ///< Pipelines since the start.
        uint64_t creationMicroseconds = 0; ///< Time for all of them.
        uint32_t longestMicroseconds = 0;
    };
    Statistics statistics() const;

    /** What the file consists of: a header that finds damage, and the data of the driver. Exposed for tests. */
    static std::string wrapCache(const std::string& data);
    static bool unwrapCache(const std::string& file, std::string& data);

private:
    void destroyPasses();
    bool isCacheUsable(const std::string& data) const;

    VKContext& _context;
    std::string _cachePath;
    VkPipelineCache _cache = VK_NULL_HANDLE;
    VKKeyMap<VKPassKey, VkRenderPass> _renderPasses;
    VKKeyMap<VKFramebufferKey, VkFramebuffer> _framebuffers;
    VKKeyMap<VKPipelineKey, VkPipeline> _pipelines;
    VKRetired<VkFramebuffer> _retiredFramebuffers;
    VKRetired<VkPipeline> _retiredPipelines;
    bool _readsTexturesInVertexShaders = false;
    uint32_t _savedCount = 0;
    Statistics _statistics;
};

CC_BACKEND_END
