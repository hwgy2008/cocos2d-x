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

#ifdef CC_USE_VULKAN

#include "VKChecker.h"

#include "renderer/backend/vulkan/VKContext.h"
#include "renderer/backend/vulkan/VKExecutor.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <unordered_map>
#include <unordered_set>

using namespace cocos2d::backend;

namespace {

using Handle = uint64_t;
template <typename T>
Handle toHandle(T object)
{
    Handle handle = 0;
    std::memcpy(&handle, &object, sizeof(object));
    return handle;
}

// ---------------------------------------------------------------------------------------------- dependencies

constexpr uint32_t GRAPHICS_ORDER[] = {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT};
constexpr uint32_t TRANSFER_ORDER[] = {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT};

/** The first scope of a dependency contains all stages before the named ones, the second one all stages after them. */
uint32_t withEarlier(uint32_t stages)
{
    uint32_t result = stages;
    const auto add = [&](const auto& order) {
        for (std::size_t i = 0; i < std::size(order); ++i)
            if (stages & order[i])
                for (std::size_t k = 0; k < i; ++k)
                    result |= order[k];
    };
    add(GRAPHICS_ORDER);
    add(TRANSFER_ORDER);
    return result;
}
uint32_t withLater(uint32_t stages)
{
    uint32_t result = stages;
    const auto add = [&](const auto& order) {
        for (std::size_t i = 0; i < std::size(order); ++i)
            if (stages & order[i])
                for (std::size_t k = i + 1; k < std::size(order); ++k)
                    result |= order[k];
    };
    add(GRAPHICS_ORDER);
    add(TRANSFER_ORDER);
    return result;
}

struct Dependency
{
    uint32_t sourceStages, sourceAccess, targetStages, targetAccess;
};

/** Who wrote something last, who read it since then, and who may use it next. */
struct Sync
{
    bool hasWrite = false, isAvailable = false;
    uint32_t writeStage = 0, writeAccess = 0;
    uint32_t orderedStages = 0;                         ///< Run after the write.
    std::vector<std::pair<uint32_t, uint32_t>> visible; ///< Stages and access that see it.
    std::map<uint32_t, uint32_t> reads;                 ///< Stage of a read, and stages that run after it.
    std::size_t nextGlobal = 0;                         ///< Position in the list of dependencies for everything.

    void apply(const Dependency& item)
    {
        const uint32_t before = withEarlier(item.sourceStages), after = withLater(item.targetStages);
        if (hasWrite && ((writeStage & before) || (orderedStages & before)))
        {
            if ((writeStage & item.sourceStages) && (writeAccess & item.sourceAccess))
                isAvailable = true;
            orderedStages |= after;
            const std::pair<uint32_t, uint32_t> reader{item.targetStages, item.targetAccess};
            if (isAvailable && std::find(visible.begin(), visible.end(), reader) == visible.end())
                visible.push_back(reader);
        }
        for (auto& read : reads)
            if ((read.first & before) || (read.second & before))
                read.second |= after;
    }
    std::string read(uint32_t stage, uint32_t access)
    {
        const bool isSeen = !hasWrite || std::any_of(visible.begin(), visible.end(), [&](const auto& item) { return (item.first & stage) && (item.second & access); });
        reads.emplace(stage, 0);
        return isSeen ? "" : "is read by stage " + std::to_string(stage) + " although nothing makes the write of stage " + std::to_string(writeStage) + " visible to it";
    }
    std::string write(uint32_t stage, uint32_t access)
    {
        std::string problem;
        if (hasWrite && !(orderedStages & stage))
            problem = "is written by stage " + std::to_string(stage) + " without waiting for the write of stage " + std::to_string(writeStage);
        for (const auto& read : reads)
            if (!(read.second & stage))
                problem = "is written by stage " + std::to_string(stage) + " without waiting for the read of stage " + std::to_string(read.first);
        *this = Sync{true, false, stage, access, 0, {}, {}, nextGlobal};
        return problem;
    }
    /** A change of the layout is a write between both sides of the dependency. */
    std::string transition(const Dependency& item)
    {
        const uint32_t before = withEarlier(item.sourceStages);
        std::string problem;
        if (hasWrite)
        {
            const bool isDirect = (writeStage & item.sourceStages) && (writeAccess & item.sourceAccess), isChained = isAvailable && (orderedStages & before);
            if (!isDirect && !isChained)
                problem = "changes its layout without waiting for the write of stage " + std::to_string(writeStage);
        }
        for (const auto& read : reads)
            if (!(read.first & before) && !(read.second & before))
                problem = "changes its layout without waiting for the read of stage " + std::to_string(read.first);
        *this = Sync{true, true, 0, 0, withLater(item.targetStages), {{item.targetStages, item.targetAccess}}, {}, nextGlobal};
        return problem;
    }
};

// ---------------------------------------------------------------------------------------------------- objects

struct Object
{
    std::string type;
    uint64_t lastSubmission = 0; ///< That uses it.
};

struct Memory
{
    VkDeviceSize size = 0;
    uint8_t* data = nullptr;
    std::map<VkDeviceSize, std::pair<VkDeviceSize, Handle>> ranges; ///< Begin to end and owner.
};

struct BufferInfo
{
    VkDeviceSize size = 0;
    VkBufferUsageFlags usage = 0;
    Handle memory = 0;
    VkDeviceSize offset = 0;
    Sync sync; ///< Of what the GPU writes.
};

struct ImageInfo
{
    VkImageCreateInfo info{};
    bool isWindow = false;
    Handle memory = 0;
    struct Part
    {
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        Sync sync;
    };
    std::vector<Part> parts; ///< For every level and layer.
    Part& part(uint32_t level, uint32_t layer) { return parts[level * info.arrayLayers + layer]; }
};

struct ViewInfo
{
    Handle image = 0;
    VkImageSubresourceRange range{};
};

struct PassInfo
{
    std::vector<VkAttachmentDescription> attachments;
    uint32_t color = VK_ATTACHMENT_UNUSED, depth = VK_ATTACHMENT_UNUSED, resolve = VK_ATTACHMENT_UNUSED;
    std::vector<VkSubpassDependency> dependencies;
    std::string format; ///< Equal for compatible passes.
};

struct FramebufferInfo
{
    std::string format;
    std::vector<Handle> views;
    uint32_t width = 0, height = 0;
};

struct PipelineInfo
{
    std::string format;
    std::vector<VkVertexInputBindingDescription> bindings;
    std::set<uint32_t> usedBindings;
    std::set<VkDynamicState> dynamic;
    Handle layout = 0;
    bool testsStencil = false, isLine = false;
};

struct SetInfo
{
    Handle layout = 0;
    std::vector<VkDescriptorImageInfo> images;
    VkDescriptorBufferInfo buffer{};
};

struct Bindings
{
    Handle pipeline = 0, vertex[2] = {}, index = 0, sets[2] = {};
    VkDeviceSize vertexOffset[2] = {}, indexOffset = 0;
    VkIndexType indexType = VK_INDEX_TYPE_UINT16;
    uint32_t dynamicOffset = 0;
    std::set<VkDynamicState> dynamic;
};

/** Memory the GPU reads, with what it contained when the work was submitted. */
struct Watched
{
    const uint8_t* data;
    std::size_t size;
    uint64_t hash;
    std::string what;
};

struct CommandBufferInfo
{
    enum class State
    {
        INITIAL,
        RECORDING,
        RECORDED
    } state = State::INITIAL;
    Handle pool = 0;
    std::vector<std::function<void()>> work;      ///< What happens on the GPU.
    std::unordered_set<Handle> objects;           ///< It refers to.
    std::vector<std::pair<const uint8_t*, std::size_t>> memory;
    std::vector<std::string> memoryNames;
    uint64_t submission = 0;
    // While recording
    Handle pass = 0, framebuffer = 0;
    Bindings bound;
};

struct Submission
{
    uint64_t serial;
    Handle fence;
    std::vector<Watched> watched;
};

struct Checker
{
    std::mutex mutex;
    VKFunctions vk;
    std::vector<std::string> errors;
    std::set<std::string> known;
    bool isLost = false; ///< See loseDevice().
    uint32_t failureInterval = 0; ///< See failSometimes().
    std::minstd_rand random;
    uint64_t calls = 0, draws = 0, barriers = 0, passes = 0, copies = 0, submissions = 0;
    std::size_t watchedBytes = 0;

    std::unordered_map<Handle, Object> objects;
    std::unordered_map<Handle, Memory> memories;
    std::unordered_map<Handle, BufferInfo> buffers;
    std::unordered_map<Handle, ImageInfo> images;
    std::unordered_map<Handle, ViewInfo> views;
    std::unordered_map<Handle, PassInfo> renderPasses;
    std::unordered_map<Handle, FramebufferInfo> framebuffers;
    std::unordered_map<Handle, PipelineInfo> pipelines;
    std::unordered_map<Handle, SetInfo> sets;
    std::unordered_map<Handle, uint32_t> setLayouts; ///< Number of textures.
    std::unordered_map<Handle, std::vector<Handle>> pools; ///< Sets of every pool.
    std::unordered_map<Handle, CommandBufferInfo> commands;
    std::unordered_map<Handle, int> semaphores; ///< 1 if it is or will be signaled.
    std::unordered_map<Handle, uint64_t> fences; ///< The submission that signals it, 0 if it is reset.
    std::unordered_map<Handle, std::vector<Handle>> swapchains; ///< Images.
    std::unordered_map<Handle, Handle> acquired;                ///< Semaphore to the image it is for.
    std::vector<Dependency> global;                             ///< Dependencies that apply to all resources.
    std::vector<Submission> pending;
    uint64_t serial = 0, completed = 0;
    const char* call = "";

    void error(const std::string& text)
    {
        if (isLost)
            return; // Nothing is executed any more, so everything may be reset and destroyed.
        const auto message = std::string(call) + ": " + text;
        if (errors.size() < 100 && known.insert(message).second)
        {
            errors.push_back(message);
            fprintf(stderr, "VKChecker: %s\n", message.c_str()); // Also what is found after the last test.
        }
    }
    /** Whether this call has to fail. */
    template <typename T>
    bool fails(T* output, uint32_t rarity = 1)
    {
        if (!failureInterval || random() % (failureInterval * rarity))
            return false;
        std::memset(output, 0xDD, sizeof(T)); // The specification leaves it undefined.
        return true;
    }
    void add(Handle handle, const char* type)
    {
        if (handle)
            objects[handle] = {type, 0};
    }
    std::string name(Handle handle)
    {
        const auto found = objects.find(handle);
        return found == objects.end() ? "a destroyed object" : found->second.type;
    }
    void use(CommandBufferInfo& commands, Handle handle, const char* what)
    {
        if (!objects.count(handle))
            error(std::string(what) + " does not exist (any more)");
        commands.objects.insert(handle);
    }
    void remove(Handle handle)
    {
        if (!handle)
            return;
        const auto found = objects.find(handle);
        if (found == objects.end())
            return error("destroys something twice");
        if (found->second.lastSubmission > completed)
            error("destroys " + found->second.type + " while the GPU uses it");
        for (const auto& item : commands)
            if (item.second.state != CommandBufferInfo::State::INITIAL && item.second.submission == 0 && item.second.objects.count(handle))
                error("destroys " + found->second.type + " that recorded commands use");
        objects.erase(found);
    }
    void refresh(Sync& sync)
    {
        for (; sync.nextGlobal < global.size(); ++sync.nextGlobal)
            sync.apply(global[sync.nextGlobal]);
    }
    std::string describe(ImageInfo& image)
    {
        return (image.isWindow ? "the window of " : "an image of ") + std::to_string(image.info.extent.width) + "x" + std::to_string(image.info.extent.height);
    }
    template <typename Function>
    void forParts(Handle handle, const VkImageSubresourceRange& range, Function&& function)
    {
        const auto found = images.find(handle);
        if (found == images.end())
            return error("uses a destroyed image");
        auto& image = found->second;
        const uint32_t levels = range.levelCount == VK_REMAINING_MIP_LEVELS ? image.info.mipLevels - range.baseMipLevel : range.levelCount;
        const uint32_t layers = range.layerCount == VK_REMAINING_ARRAY_LAYERS ? image.info.arrayLayers - range.baseArrayLayer : range.layerCount;
        if (range.baseMipLevel + levels > image.info.mipLevels || range.baseArrayLayer + layers > image.info.arrayLayers)
            return error("uses levels or layers " + describe(image) + " does not have");
        for (uint32_t level = range.baseMipLevel; level < range.baseMipLevel + levels; ++level)
        {
            for (uint32_t layer = range.baseArrayLayer; layer < range.baseArrayLayer + layers; ++layer)
            {
                auto& part = image.part(level, layer);
                refresh(part.sync);
                function(image, part);
            }
        }
    }
    void expectLayout(ImageInfo& image, const ImageInfo::Part& part, VkImageLayout layout)
    {
        if (part.layout != layout)
            error(describe(image) + " is in layout " + std::to_string(part.layout) + ", not in " + std::to_string(layout));
    }
    void report(ImageInfo& image, const std::string& problem)
    {
        if (!problem.empty())
            error(describe(image) + " " + problem);
    }
    uint64_t hash(const uint8_t* data, std::size_t size)
    {
        uint64_t value = 14695981039346656037ull;
        for (; size >= 8; size -= 8, data += 8)
        {
            uint64_t word;
            std::memcpy(&word, data, 8);
            value = (value ^ word) * 0x9e3779b97f4a7c15ull;
            value ^= value >> 29;
        }
        for (; size; --size, ++data)
            value = (value ^ *data) * 1099511628211ull;
        return value;
    }
    const uint8_t* mapped(Handle buffer)
    {
        const auto& info = buffers[buffer];
        const auto memory = memories.find(info.memory);
        return memory == memories.end() || !memory->second.data ? nullptr : memory->second.data + info.offset;
    }
    /** What is in this memory must not change until the work is done. */
    void watch(CommandBufferInfo& commands, Handle buffer, VkDeviceSize offset, VkDeviceSize size, const char* what)
    {
        const auto& info = buffers[buffer];
        if (offset + size > info.size)
            return error(std::string(what) + " end at " + std::to_string(offset + size) + ", behind the " + std::to_string(info.size) + " bytes of the buffer");
        if (const auto data = mapped(buffer))
        {
            commands.memory.push_back({data + offset, static_cast<std::size_t>(size)});
            commands.memoryNames.push_back(what);
        }
    }
    void finish(uint64_t upTo)
    {
        for (auto item = pending.begin(); item != pending.end() && item->serial <= upTo;)
        {
            for (const auto& watched : item->watched)
                if (hash(watched.data, watched.size) != watched.hash)
                    error(watched.what + " changed before the GPU was done with them");
            item = pending.erase(item);
        }
        completed = std::max(completed, upTo);
    }
    CommandBufferInfo& recording(VkCommandBuffer buffer, const char* name, bool isInPass)
    {
        call = name;
        ++calls;
        auto& info = commands[toHandle(buffer)];
        if (info.state != CommandBufferInfo::State::RECORDING)
            error("the command buffer is not recorded");
        if ((info.pass != 0) != isInPass)
            error(isInPass ? "is only allowed in a render pass" : "is not allowed in a render pass");
        return info;
    }
};

Checker& checker()
{
    // Never destroyed: the render thread can still be busy with the last frame when the process ends.
    static auto& instance = *new Checker;
    return instance;
}

struct Lock
{
    explicit Lock(const char* call)
    : c(checker())
    , guard(c.mutex)
    {
        c.call = call;
        ++c.calls;
    }
    Checker& c;
    std::lock_guard<std::mutex> guard;
};

// ----------------------------------------------------------------------------------------- create and destroy

#define CREATE(Name, Info, Type)                                                                                                                \
    VKAPI_ATTR VkResult VKAPI_CALL create##Name(VkDevice device, const Info* info, const VkAllocationCallbacks* callbacks, Type* object)         \
    {                                                                                                                                          \
        Lock lock("vkCreate" #Name);                                                                                                           \
        if (lock.c.fails(object))                                                                                                                  \
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;                                                                                                  \
        const auto result = lock.c.vk.Create##Name(device, info, callbacks, object);                                                           \
        if (result == VK_SUCCESS)                                                                                                              \
        {                                                                                                                                      \
            lock.c.add(toHandle(*object), #Name);                                                                                              \
            on##Name(lock.c, *info, toHandle(*object));                                                                                        \
        }                                                                                                                                      \
        return result;                                                                                                                         \
    }
#define DESTROY(Name, Type)                                                                                    \
    VKAPI_ATTR void VKAPI_CALL destroy##Name(VkDevice device, Type object, const VkAllocationCallbacks* callbacks) \
    {                                                                                                          \
        Lock lock("vkDestroy" #Name);                                                                          \
        lock.c.remove(toHandle(object));                                                                       \
        if (object)                                                                                            \
            gone##Name(lock.c, toHandle(object));                                                              \
        lock.c.vk.Destroy##Name(device, object, callbacks);                                                    \
    }
#define NOTHING_TO_NOTE(Name, Info)                \
    void on##Name(Checker&, const Info&, Handle) {} \
    void gone##Name(Checker&, Handle) {}

NOTHING_TO_NOTE(Sampler, VkSamplerCreateInfo)
NOTHING_TO_NOTE(ShaderModule, VkShaderModuleCreateInfo)
NOTHING_TO_NOTE(PipelineLayout, VkPipelineLayoutCreateInfo)
NOTHING_TO_NOTE(PipelineCache, VkPipelineCacheCreateInfo)
NOTHING_TO_NOTE(CommandPool, VkCommandPoolCreateInfo)

void onBuffer(Checker& c, const VkBufferCreateInfo& info, Handle handle)
{
    c.buffers[handle] = {};
    c.buffers[handle].size = info.size;
    c.buffers[handle].usage = info.usage;
    c.buffers[handle].sync.nextGlobal = c.global.size();
}
void release(Checker& c, Handle memory, Handle owner)
{
    auto& ranges = c.memories[memory].ranges;
    for (auto item = ranges.begin(); item != ranges.end();)
        item = item->second.second == owner ? ranges.erase(item) : std::next(item);
}
void goneBuffer(Checker& c, Handle handle)
{
    release(c, c.buffers[handle].memory, handle);
    c.buffers.erase(handle);
}
void addImage(Checker& c, const VkImageCreateInfo& info, Handle handle, bool isWindow)
{
    auto& image = c.images[handle];
    image = {};
    image.info = info;
    image.isWindow = isWindow;
    image.parts.resize(info.mipLevels * info.arrayLayers);
    for (auto& part : image.parts)
        part.sync.nextGlobal = c.global.size();
}
void onImage(Checker& c, const VkImageCreateInfo& info, Handle handle) { addImage(c, info, handle, false); }
void goneImage(Checker& c, Handle handle)
{
    release(c, c.images[handle].memory, handle);
    c.images.erase(handle);
}
void onImageView(Checker& c, const VkImageViewCreateInfo& info, Handle handle)
{
    if (!c.images.count(toHandle(info.image)))
        c.error("the image does not exist");
    c.views[handle] = {toHandle(info.image), info.subresourceRange};
}
void goneImageView(Checker& c, Handle handle) { c.views.erase(handle); }
void onRenderPass(Checker& c, const VkRenderPassCreateInfo& info, Handle handle)
{
    auto& pass = c.renderPasses[handle];
    pass = {};
    pass.attachments.assign(info.pAttachments, info.pAttachments + info.attachmentCount);
    const auto& subpass = info.pSubpasses[0];
    if (subpass.colorAttachmentCount)
        pass.color = subpass.pColorAttachments[0].attachment;
    if (subpass.pResolveAttachments)
        pass.resolve = subpass.pResolveAttachments[0].attachment;
    if (subpass.pDepthStencilAttachment)
        pass.depth = subpass.pDepthStencilAttachment->attachment;
    pass.dependencies.assign(info.pDependencies, info.pDependencies + info.dependencyCount);
    for (const auto& item : pass.attachments)
        pass.format += std::to_string(item.format) + "x" + std::to_string(item.samples) + " ";
    for (const auto& item : pass.dependencies)
        pass.format += std::to_string(item.srcStageMask) + "/" + std::to_string(item.dstStageMask) + "/" + std::to_string(item.srcAccessMask) + "/" + std::to_string(item.dstAccessMask) + " ";
    for (const auto& item : pass.attachments)
        if (item.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED && (item.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD || item.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD))
            c.error("loads an attachment whose content is undefined");
}
void goneRenderPass(Checker& c, Handle handle) { c.renderPasses.erase(handle); }
void onFramebuffer(Checker& c, const VkFramebufferCreateInfo& info, Handle handle)
{
    auto& framebuffer = c.framebuffers[handle];
    framebuffer = {c.renderPasses[toHandle(info.renderPass)].format, {}, info.width, info.height};
    for (uint32_t i = 0; i < info.attachmentCount; ++i)
    {
        const auto view = toHandle(info.pAttachments[i]);
        framebuffer.views.push_back(view);
        auto& image = c.images[c.views[view].image];
        if (image.info.extent.width < info.width || image.info.extent.height < info.height)
            c.error("is bigger than its images");
    }
}
void goneFramebuffer(Checker& c, Handle handle) { c.framebuffers.erase(handle); }
void onDescriptorSetLayout(Checker& c, const VkDescriptorSetLayoutCreateInfo& info, Handle handle)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < info.bindingCount; ++i)
        count += info.pBindings[i].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? info.pBindings[i].descriptorCount : 0;
    c.setLayouts[handle] = count;
}
void goneDescriptorSetLayout(Checker& c, Handle handle) { c.setLayouts.erase(handle); }
void onDescriptorPool(Checker&, const VkDescriptorPoolCreateInfo&, Handle) {}
void goneDescriptorPool(Checker& c, Handle handle)
{
    for (const auto set : c.pools[handle])
    {
        c.remove(set);
        c.sets.erase(set);
    }
    c.pools.erase(handle);
}
void onFence(Checker& c, const VkFenceCreateInfo&, Handle handle) { c.fences[handle] = 0; }
void goneFence(Checker& c, Handle handle) { c.fences.erase(handle); }
void onSemaphore(Checker& c, const VkSemaphoreCreateInfo&, Handle handle) { c.semaphores[handle] = 0; }
void goneSemaphore(Checker& c, Handle handle) { c.semaphores.erase(handle); }
void gonePipeline(Checker& c, Handle handle) { c.pipelines.erase(handle); }

CREATE(Buffer, VkBufferCreateInfo, VkBuffer)
CREATE(Image, VkImageCreateInfo, VkImage)
CREATE(ImageView, VkImageViewCreateInfo, VkImageView)
CREATE(Sampler, VkSamplerCreateInfo, VkSampler)
CREATE(ShaderModule, VkShaderModuleCreateInfo, VkShaderModule)
CREATE(RenderPass, VkRenderPassCreateInfo, VkRenderPass)
CREATE(Framebuffer, VkFramebufferCreateInfo, VkFramebuffer)
CREATE(DescriptorSetLayout, VkDescriptorSetLayoutCreateInfo, VkDescriptorSetLayout)
CREATE(DescriptorPool, VkDescriptorPoolCreateInfo, VkDescriptorPool)
CREATE(PipelineLayout, VkPipelineLayoutCreateInfo, VkPipelineLayout)
CREATE(PipelineCache, VkPipelineCacheCreateInfo, VkPipelineCache)
CREATE(Fence, VkFenceCreateInfo, VkFence)
CREATE(Semaphore, VkSemaphoreCreateInfo, VkSemaphore)
CREATE(CommandPool, VkCommandPoolCreateInfo, VkCommandPool)
DESTROY(Buffer, VkBuffer)
DESTROY(Image, VkImage)
DESTROY(ImageView, VkImageView)
DESTROY(Sampler, VkSampler)
DESTROY(ShaderModule, VkShaderModule)
DESTROY(RenderPass, VkRenderPass)
DESTROY(Framebuffer, VkFramebuffer)
DESTROY(DescriptorSetLayout, VkDescriptorSetLayout)
DESTROY(DescriptorPool, VkDescriptorPool)
DESTROY(PipelineLayout, VkPipelineLayout)
DESTROY(PipelineCache, VkPipelineCache)
DESTROY(Fence, VkFence)
DESTROY(Semaphore, VkSemaphore)
DESTROY(CommandPool, VkCommandPool)
DESTROY(Pipeline, VkPipeline)

VKAPI_ATTR VkResult VKAPI_CALL createGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* callbacks, VkPipeline* pipelines)
{
    Lock lock("vkCreateGraphicsPipelines");
    auto& c = lock.c;
    if (c.fails(pipelines))
    {
        pipelines[0] = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    const auto result = c.vk.CreateGraphicsPipelines(device, cache, count, infos, callbacks, pipelines);
    if (result != VK_SUCCESS)
        return result;
    const auto& info = infos[0];
    const auto handle = toHandle(pipelines[0]);
    c.add(handle, "Pipeline");
    auto& pipeline = c.pipelines[handle];
    pipeline = {};
    pipeline.format = c.renderPasses[toHandle(info.renderPass)].format;
    pipeline.layout = toHandle(info.layout);
    pipeline.bindings.assign(info.pVertexInputState->pVertexBindingDescriptions, info.pVertexInputState->pVertexBindingDescriptions + info.pVertexInputState->vertexBindingDescriptionCount);
    for (uint32_t i = 0; i < info.pVertexInputState->vertexAttributeDescriptionCount; ++i)
        pipeline.usedBindings.insert(info.pVertexInputState->pVertexAttributeDescriptions[i].binding);
    pipeline.dynamic.insert(info.pDynamicState->pDynamicStates, info.pDynamicState->pDynamicStates + info.pDynamicState->dynamicStateCount);
    pipeline.testsStencil = info.pDepthStencilState->stencilTestEnable;
    const auto topology = info.pInputAssemblyState->topology;
    pipeline.isLine = topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST || topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL allocateMemory(VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory)
{
    Lock lock("vkAllocateMemory");
    if (lock.c.fails(memory))
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const auto result = lock.c.vk.AllocateMemory(device, info, callbacks, memory);
    if (result == VK_SUCCESS)
    {
        lock.c.add(toHandle(*memory), "DeviceMemory");
        lock.c.memories[toHandle(*memory)] = {info->allocationSize, nullptr, {}};
    }
    return result;
}
VKAPI_ATTR void VKAPI_CALL freeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* callbacks)
{
    Lock lock("vkFreeMemory");
    lock.c.remove(toHandle(memory));
    if (!lock.c.memories[toHandle(memory)].ranges.empty())
        lock.c.error("frees memory that a buffer or image still has");
    lock.c.memories.erase(toHandle(memory));
    lock.c.vk.FreeMemory(device, memory, callbacks);
}
VKAPI_ATTR VkResult VKAPI_CALL mapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags flags, void** data)
{
    Lock lock("vkMapMemory");
    const auto result = lock.c.vk.MapMemory(device, memory, offset, size, flags, data);
    if (result == VK_SUCCESS)
        lock.c.memories[toHandle(memory)].data = static_cast<uint8_t*>(*data) - offset;
    return result;
}
void bind(Checker& c, Handle memory, VkDeviceSize offset, const VkMemoryRequirements& requirements, Handle owner)
{
    auto& target = c.memories[memory];
    if (offset % requirements.alignment)
        c.error("the offset is not aligned");
    if (offset + requirements.size > target.size)
        c.error("reaches past the end of the memory");
    for (const auto& range : target.ranges)
        if (range.first < offset + requirements.size && offset < range.second.first)
            c.error("overlaps with " + c.name(range.second.second));
    target.ranges[offset] = {offset + requirements.size, owner};
}
VKAPI_ATTR VkResult VKAPI_CALL bindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
    Lock lock("vkBindBufferMemory");
    VkMemoryRequirements requirements;
    lock.c.vk.GetBufferMemoryRequirements(device, buffer, &requirements);
    bind(lock.c, toHandle(memory), offset, requirements, toHandle(buffer));
    lock.c.buffers[toHandle(buffer)].memory = toHandle(memory);
    lock.c.buffers[toHandle(buffer)].offset = offset;
    return lock.c.vk.BindBufferMemory(device, buffer, memory, offset);
}
VKAPI_ATTR VkResult VKAPI_CALL bindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
    Lock lock("vkBindImageMemory");
    VkMemoryRequirements requirements;
    lock.c.vk.GetImageMemoryRequirements(device, image, &requirements);
    bind(lock.c, toHandle(memory), offset, requirements, toHandle(image));
    lock.c.images[toHandle(image)].memory = toHandle(memory);
    return lock.c.vk.BindImageMemory(device, image, memory, offset);
}

VKAPI_ATTR VkResult VKAPI_CALL allocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* sets)
{
    Lock lock("vkAllocateDescriptorSets");
    if (lock.c.fails(sets))
    {
        sets[0] = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    const auto result = lock.c.vk.AllocateDescriptorSets(device, info, sets);
    for (uint32_t i = 0; result == VK_SUCCESS && i < info->descriptorSetCount; ++i)
    {
        const auto handle = toHandle(sets[i]);
        lock.c.add(handle, "DescriptorSet");
        lock.c.pools[toHandle(info->descriptorPool)].push_back(handle);
        lock.c.sets[handle] = {};
        lock.c.sets[handle].layout = toHandle(info->pSetLayouts[i]);
    }
    return result;
}
VKAPI_ATTR void VKAPI_CALL updateDescriptorSets(VkDevice device, uint32_t count, const VkWriteDescriptorSet* writes, uint32_t copyCount, const VkCopyDescriptorSet* copies)
{
    Lock lock("vkUpdateDescriptorSets");
    auto& c = lock.c;
    std::vector<Handle> cleared;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto handle = toHandle(writes[i].dstSet);
        if (c.objects[handle].lastSubmission > c.completed)
            c.error("changes a set while the GPU uses it");
        for (const auto& item : c.commands)
            if (item.second.state != CommandBufferInfo::State::INITIAL && item.second.submission == 0 && item.second.objects.count(handle))
                c.error("changes a set that recorded commands use");
        auto& set = c.sets[handle];
        if (std::find(cleared.begin(), cleared.end(), handle) == cleared.end())
        {
            set.images.clear();
            cleared.push_back(handle);
        }
        if (writes[i].pBufferInfo)
            set.buffer = writes[i].pBufferInfo[0];
        for (uint32_t k = 0; writes[i].pImageInfo && k < writes[i].descriptorCount; ++k)
            set.images.push_back(writes[i].pImageInfo[k]);
    }
    c.vk.UpdateDescriptorSets(device, count, writes, copyCount, copies);
}

// -------------------------------------------------------------------------------------------- command buffers

VKAPI_ATTR VkResult VKAPI_CALL allocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* buffers)
{
    Lock lock("vkAllocateCommandBuffers");
    const auto result = lock.c.vk.AllocateCommandBuffers(device, info, buffers);
    for (uint32_t i = 0; result == VK_SUCCESS && i < info->commandBufferCount; ++i)
    {
        lock.c.commands[toHandle(buffers[i])] = {};
        lock.c.commands[toHandle(buffers[i])].pool = toHandle(info->commandPool);
    }
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL resetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags)
{
    Lock lock("vkResetCommandPool");
    for (auto& item : lock.c.commands)
    {
        if (item.second.pool != toHandle(pool))
            continue;
        if (item.second.submission > lock.c.completed)
            lock.c.error("the GPU still executes a command buffer of it");
        item.second = {};
        item.second.pool = toHandle(pool);
    }
    return lock.c.vk.ResetCommandPool(device, pool, flags);
}
VKAPI_ATTR VkResult VKAPI_CALL beginCommandBuffer(VkCommandBuffer buffer, const VkCommandBufferBeginInfo* info)
{
    Lock lock("vkBeginCommandBuffer");
    auto& item = lock.c.commands[toHandle(buffer)];
    if (item.state != CommandBufferInfo::State::INITIAL)
        lock.c.error("the command buffer was not reset");
    item.state = CommandBufferInfo::State::RECORDING;
    return lock.c.vk.BeginCommandBuffer(buffer, info);
}
VKAPI_ATTR VkResult VKAPI_CALL endCommandBuffer(VkCommandBuffer buffer)
{
    Lock lock("vkEndCommandBuffer");
    auto& item = lock.c.recording(buffer, "vkEndCommandBuffer", false);
    item.state = CommandBufferInfo::State::RECORDED;
    return lock.c.vk.EndCommandBuffer(buffer);
}

VKAPI_ATTR void VKAPI_CALL cmdPipelineBarrier(VkCommandBuffer buffer, VkPipelineStageFlags source, VkPipelineStageFlags target, VkDependencyFlags flags, uint32_t memoryCount, const VkMemoryBarrier* memory, uint32_t bufferCount,
    const VkBufferMemoryBarrier* bufferBarriers, uint32_t imageCount, const VkImageMemoryBarrier* images)
{
    Lock lock("vkCmdPipelineBarrier");
    auto& c = lock.c;
    auto& commands = c.recording(buffer, "vkCmdPipelineBarrier", false);
    ++c.barriers;
    if (!source || !target)
        c.error("has no stages");
    // Access that no stage can have is a mistake.
    const auto check = [&](uint32_t stages, uint32_t access) {
        const std::pair<uint32_t, uint32_t> NEEDS[] = {{VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT}, {VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT},
            {VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT},
            {VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT},
            {VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT}};
        for (const auto& item : NEEDS)
            if ((access & item.first) && !(stages & item.second))
                c.error("the stages " + std::to_string(stages) + " cannot have the access " + std::to_string(access));
    };
    for (uint32_t i = 0; i < memoryCount; ++i)
    {
        check(source, memory[i].srcAccessMask);
        check(target, memory[i].dstAccessMask);
        const Dependency item{source, memory[i].srcAccessMask, target, memory[i].dstAccessMask};
        commands.work.push_back([&c, item] { c.global.push_back(item); });
    }
    for (uint32_t i = 0; i < imageCount; ++i)
    {
        const auto item = images[i];
        check(source, item.srcAccessMask);
        check(target, item.dstAccessMask);
        c.use(commands, toHandle(item.image), "the image");
        commands.work.push_back([&c, item, source, target] {
            const Dependency dependency{source, item.srcAccessMask, target, item.dstAccessMask};
            c.forParts(toHandle(item.image), item.subresourceRange, [&](ImageInfo& image, ImageInfo::Part& part) {
                if (item.oldLayout != VK_IMAGE_LAYOUT_UNDEFINED)
                    c.expectLayout(image, part, item.oldLayout);
                if (item.oldLayout == item.newLayout)
                    part.sync.apply(dependency);
                else
                    c.report(image, part.sync.transition(dependency));
                part.layout = item.newLayout;
            });
        });
    }
    c.vk.CmdPipelineBarrier(buffer, source, target, flags, memoryCount, memory, bufferCount, bufferBarriers, imageCount, images);
}

void transfer(Checker& c, CommandBufferInfo& commands, VkImage image, VkImageLayout layout, const VkImageSubresourceRange& range, bool isWrite)
{
    c.use(commands, toHandle(image), "the image");
    commands.work.push_back([&c, image, layout, range, isWrite] {
        c.forParts(toHandle(image), range, [&](ImageInfo& info, ImageInfo::Part& part) {
            c.expectLayout(info, part, layout);
            c.report(info, isWrite ? part.sync.write(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT) : part.sync.read(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT));
        });
    });
}
VkImageSubresourceRange toRange(const VkImageSubresourceLayers& layers)
{
    return {layers.aspectMask, layers.mipLevel, 1, layers.baseArrayLayer, layers.layerCount};
}
/** Bytes of the rows and columns of a copy. */
VkDeviceSize bytesOf(VkFormat format, const VkExtent3D& extent)
{
    uint32_t block = 1, bytes = 4;
    switch (format)
    {
        case VK_FORMAT_R8_UNORM: bytes = 1; break;
        case VK_FORMAT_R8G8_UNORM:
        case VK_FORMAT_R5G6B5_UNORM_PACK16:
        case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
        case VK_FORMAT_A1R5G5B5_UNORM_PACK16: bytes = 2; break;
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
        case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK: block = 4; bytes = 8; break;
        case VK_FORMAT_BC2_UNORM_BLOCK:
        case VK_FORMAT_BC3_UNORM_BLOCK:
        case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
        case VK_FORMAT_ASTC_4x4_UNORM_BLOCK: block = 4; bytes = 16; break;
        case VK_FORMAT_ASTC_5x5_UNORM_BLOCK: block = 5; bytes = 16; break;
        case VK_FORMAT_ASTC_6x6_UNORM_BLOCK: block = 6; bytes = 16; break;
        case VK_FORMAT_ASTC_8x8_UNORM_BLOCK: block = 8; bytes = 16; break;
        default: break;
    }
    return VkDeviceSize((extent.width + block - 1) / block) * ((extent.height + block - 1) / block) * bytes;
}
void checkRegion(Checker& c, VkImage image, const VkImageSubresourceLayers& layers, const VkOffset3D& offset, const VkExtent3D& extent)
{
    const auto found = c.images.find(toHandle(image));
    if (found == c.images.end())
        return;
    const auto& info = found->second.info;
    const uint32_t width = std::max(info.extent.width >> layers.mipLevel, 1u), height = std::max(info.extent.height >> layers.mipLevel, 1u);
    if (layers.mipLevel >= info.mipLevels || layers.baseArrayLayer + layers.layerCount > info.arrayLayers || offset.x < 0 || offset.y < 0 || offset.x + extent.width > width || offset.y + extent.height > height || !extent.width || !extent.height)
        c.error("the region is not inside of " + c.describe(found->second));
}
void checkCopyOffset(Checker& c, VkImage image, VkDeviceSize offset)
{
    const auto bytes = bytesOf(c.images[toHandle(image)].info.format, {1, 1, 1});
    if (offset % 4 || offset % bytes)
        c.error("the offset in the buffer is not aligned");
}

VKAPI_ATTR void VKAPI_CALL cmdCopyBufferToImage(VkCommandBuffer buffer, VkBuffer source, VkImage target, VkImageLayout layout, uint32_t count, const VkBufferImageCopy* regions)
{
    Lock lock("vkCmdCopyBufferToImage");
    auto& commands = lock.c.recording(buffer, "vkCmdCopyBufferToImage", false);
    ++lock.c.copies;
    lock.c.use(commands, toHandle(source), "the buffer");
    for (uint32_t i = 0; i < count; ++i)
    {
        checkRegion(lock.c, target, regions[i].imageSubresource, regions[i].imageOffset, regions[i].imageExtent);
        checkCopyOffset(lock.c, target, regions[i].bufferOffset);
        lock.c.watch(commands, toHandle(source), regions[i].bufferOffset, bytesOf(lock.c.images[toHandle(target)].info.format, regions[i].imageExtent) * regions[i].imageSubresource.layerCount, "the bytes of a texture");
        transfer(lock.c, commands, target, layout, toRange(regions[i].imageSubresource), true);
    }
    lock.c.vk.CmdCopyBufferToImage(buffer, source, target, layout, count, regions);
}
VKAPI_ATTR void VKAPI_CALL cmdCopyImageToBuffer(VkCommandBuffer buffer, VkImage source, VkImageLayout layout, VkBuffer target, uint32_t count, const VkBufferImageCopy* regions)
{
    Lock lock("vkCmdCopyImageToBuffer");
    auto& c = lock.c;
    auto& commands = c.recording(buffer, "vkCmdCopyImageToBuffer", false);
    ++c.copies;
    c.use(commands, toHandle(target), "the buffer");
    for (uint32_t i = 0; i < count; ++i)
    {
        checkRegion(c, source, regions[i].imageSubresource, regions[i].imageOffset, regions[i].imageExtent);
        checkCopyOffset(c, source, regions[i].bufferOffset);
        if (regions[i].bufferOffset + bytesOf(c.images[toHandle(source)].info.format, regions[i].imageExtent) > c.buffers[toHandle(target)].size)
            c.error("writes past the end of the buffer");
        transfer(c, commands, source, layout, toRange(regions[i].imageSubresource), false);
        // Different parts of one buffer count as one, but every readback is waited for before the next one.
        commands.work.push_back([&c, target] {
            auto& sync = c.buffers[toHandle(target)].sync;
            c.refresh(sync);
            sync = Sync{true, false, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0, {}, {}, sync.nextGlobal};
        });
    }
    c.vk.CmdCopyImageToBuffer(buffer, source, layout, target, count, regions);
}
VKAPI_ATTR void VKAPI_CALL cmdCopyImage(VkCommandBuffer buffer, VkImage source, VkImageLayout sourceLayout, VkImage target, VkImageLayout targetLayout, uint32_t count, const VkImageCopy* regions)
{
    Lock lock("vkCmdCopyImage");
    auto& commands = lock.c.recording(buffer, "vkCmdCopyImage", false);
    ++lock.c.copies;
    for (uint32_t i = 0; i < count; ++i)
    {
        checkRegion(lock.c, source, regions[i].srcSubresource, regions[i].srcOffset, regions[i].extent);
        checkRegion(lock.c, target, regions[i].dstSubresource, regions[i].dstOffset, regions[i].extent);
        transfer(lock.c, commands, source, sourceLayout, toRange(regions[i].srcSubresource), false);
        transfer(lock.c, commands, target, targetLayout, toRange(regions[i].dstSubresource), true);
    }
    lock.c.vk.CmdCopyImage(buffer, source, sourceLayout, target, targetLayout, count, regions);
}
VKAPI_ATTR void VKAPI_CALL cmdBlitImage(VkCommandBuffer buffer, VkImage source, VkImageLayout sourceLayout, VkImage target, VkImageLayout targetLayout, uint32_t count, const VkImageBlit* regions, VkFilter filter)
{
    Lock lock("vkCmdBlitImage");
    auto& commands = lock.c.recording(buffer, "vkCmdBlitImage", false);
    ++lock.c.copies;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto extent = [](const VkOffset3D(&offsets)[2]) { return VkExtent3D{static_cast<uint32_t>(offsets[1].x - offsets[0].x), static_cast<uint32_t>(offsets[1].y - offsets[0].y), 1}; };
        checkRegion(lock.c, source, regions[i].srcSubresource, regions[i].srcOffsets[0], extent(regions[i].srcOffsets));
        checkRegion(lock.c, target, regions[i].dstSubresource, regions[i].dstOffsets[0], extent(regions[i].dstOffsets));
        transfer(lock.c, commands, source, sourceLayout, toRange(regions[i].srcSubresource), false);
        transfer(lock.c, commands, target, targetLayout, toRange(regions[i].dstSubresource), true);
    }
    lock.c.vk.CmdBlitImage(buffer, source, sourceLayout, target, targetLayout, count, regions, filter);
}
VKAPI_ATTR void VKAPI_CALL cmdClearColorImage(VkCommandBuffer buffer, VkImage image, VkImageLayout layout, const VkClearColorValue* color, uint32_t count, const VkImageSubresourceRange* ranges)
{
    Lock lock("vkCmdClearColorImage");
    auto& commands = lock.c.recording(buffer, "vkCmdClearColorImage", false);
    for (uint32_t i = 0; i < count; ++i)
        transfer(lock.c, commands, image, layout, ranges[i], true);
    lock.c.vk.CmdClearColorImage(buffer, image, layout, color, count, ranges);
}
VKAPI_ATTR void VKAPI_CALL cmdClearDepthStencilImage(VkCommandBuffer buffer, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue* value, uint32_t count, const VkImageSubresourceRange* ranges)
{
    Lock lock("vkCmdClearDepthStencilImage");
    auto& commands = lock.c.recording(buffer, "vkCmdClearDepthStencilImage", false);
    for (uint32_t i = 0; i < count; ++i)
        transfer(lock.c, commands, image, layout, ranges[i], true);
    lock.c.vk.CmdClearDepthStencilImage(buffer, image, layout, value, count, ranges);
}

/** Calls the function with every attachment, how it is used, and the stages of its first and last use. */
template <typename Function>
void forAttachments(Checker& c, Handle passHandle, Handle framebufferHandle, Function&& function)
{
    const auto& pass = c.renderPasses[passHandle];
    const auto& framebuffer = c.framebuffers[framebufferHandle];
    for (uint32_t i = 0; i < pass.attachments.size() && i < framebuffer.views.size(); ++i)
    {
        const auto view = c.views.find(framebuffer.views[i]);
        if (view == c.views.end())
        {
            c.error("an attachment was destroyed");
            continue;
        }
        c.forParts(view->second.image, view->second.range, [&](ImageInfo& image, ImageInfo::Part& part) { function(image, part, pass.attachments[i], i == pass.depth); });
    }
}

VKAPI_ATTR void VKAPI_CALL cmdBeginRenderPass(VkCommandBuffer buffer, const VkRenderPassBeginInfo* info, VkSubpassContents contents)
{
    Lock lock("vkCmdBeginRenderPass");
    auto& c = lock.c;
    auto& commands = c.recording(buffer, "vkCmdBeginRenderPass", false);
    ++c.passes;
    const auto pass = toHandle(info->renderPass), framebuffer = toHandle(info->framebuffer);
    c.use(commands, pass, "the render pass");
    c.use(commands, framebuffer, "the framebuffer");
    for (const auto view : c.framebuffers[framebuffer].views)
    {
        c.use(commands, view, "an attachment");
        c.use(commands, c.views[view].image, "the image of an attachment");
    }
    if (c.renderPasses[pass].format != c.framebuffers[framebuffer].format)
        c.error("the framebuffer was made for another kind of pass");
    if (info->renderArea.offset.x < 0 || info->renderArea.extent.width + info->renderArea.offset.x > c.framebuffers[framebuffer].width || info->renderArea.extent.height + info->renderArea.offset.y > c.framebuffers[framebuffer].height)
        c.error("the area is bigger than the framebuffer");
    commands.pass = pass;
    commands.framebuffer = framebuffer;
    commands.work.push_back([&c, pass, framebuffer] {
        Dependency dependency{VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0};
        for (const auto& item : c.renderPasses[pass].dependencies)
            if (item.srcSubpass == VK_SUBPASS_EXTERNAL)
                dependency = {item.srcStageMask, item.srcAccessMask, item.dstStageMask, item.dstAccessMask};
        forAttachments(c, pass, framebuffer, [&](ImageInfo& image, ImageInfo::Part& part, const VkAttachmentDescription& description, bool isDepth) {
            const auto during = isDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            if (description.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED)
                c.expectLayout(image, part, description.initialLayout);
            if (description.initialLayout == during)
                part.sync.apply(dependency);
            else
                c.report(image, part.sync.transition(dependency));
            part.layout = during;
            const bool loads = description.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD || (isDepth && description.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
            if (loads && isDepth)
                c.report(image, part.sync.read(VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT));
            else if (loads)
                c.report(image, part.sync.read(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT));
            // Everything the pass writes counts as one, because its own order is guaranteed.
            Sync sync = part.sync;
            sync.reads.clear();
            c.report(image, isDepth ? sync.write(VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) : sync.write(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT));
            part.sync = sync;
        });
        c.global.push_back(dependency);
    });
    c.vk.CmdBeginRenderPass(buffer, info, contents);
}
VKAPI_ATTR void VKAPI_CALL cmdEndRenderPass(VkCommandBuffer buffer)
{
    Lock lock("vkCmdEndRenderPass");
    auto& c = lock.c;
    auto& commands = c.recording(buffer, "vkCmdEndRenderPass", true);
    const auto pass = commands.pass, framebuffer = commands.framebuffer;
    commands.pass = commands.framebuffer = 0;
    commands.work.push_back([&c, pass, framebuffer] {
        Dependency dependency{VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0};
        for (const auto& item : c.renderPasses[pass].dependencies)
            if (item.dstSubpass == VK_SUBPASS_EXTERNAL)
                dependency = {item.srcStageMask, item.srcAccessMask, item.dstStageMask, item.dstAccessMask};
        c.global.push_back(dependency);
        forAttachments(c, pass, framebuffer, [&](ImageInfo& image, ImageInfo::Part& part, const VkAttachmentDescription& description, bool isDepth) {
            const uint32_t stage = isDepth ? VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            const uint32_t access = isDepth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            part.sync = Sync{true, false, stage, access, 0, {}, {}, part.sync.nextGlobal};
            if (description.finalLayout == part.layout)
                part.sync.apply(dependency);
            else
                c.report(image, part.sync.transition(dependency));
            part.layout = description.finalLayout;
        });
    });
    c.vk.CmdEndRenderPass(buffer);
}
VKAPI_ATTR void VKAPI_CALL cmdClearAttachments(VkCommandBuffer buffer, uint32_t count, const VkClearAttachment* attachments, uint32_t rectCount, const VkClearRect* rects)
{
    Lock lock("vkCmdClearAttachments");
    auto& commands = lock.c.recording(buffer, "vkCmdClearAttachments", true);
    const auto& framebuffer = lock.c.framebuffers[commands.framebuffer];
    for (uint32_t i = 0; i < rectCount; ++i)
        if (rects[i].rect.offset.x < 0 || rects[i].rect.offset.y < 0 || rects[i].rect.offset.x + rects[i].rect.extent.width > framebuffer.width || rects[i].rect.offset.y + rects[i].rect.extent.height > framebuffer.height)
            lock.c.error("the area is bigger than the framebuffer");
    lock.c.vk.CmdClearAttachments(buffer, count, attachments, rectCount, rects);
}

// ----------------------------------------------------------------------------------------------- state, draws

CommandBufferInfo& anywhere(Checker& c, VkCommandBuffer buffer, const char* name)
{
    c.call = name;
    auto& info = c.commands[toHandle(buffer)];
    if (info.state != CommandBufferInfo::State::RECORDING)
        c.error("the command buffer is not recorded");
    return info;
}

VKAPI_ATTR void VKAPI_CALL cmdBindPipeline(VkCommandBuffer buffer, VkPipelineBindPoint point, VkPipeline pipeline)
{
    Lock lock("vkCmdBindPipeline");
    auto& commands = anywhere(lock.c, buffer, "vkCmdBindPipeline");
    lock.c.use(commands, toHandle(pipeline), "the pipeline");
    commands.bound.pipeline = toHandle(pipeline);
    // What the pipeline fixes replaces what was set before.
    for (const auto state : {VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR})
        if (!lock.c.pipelines[toHandle(pipeline)].dynamic.count(state))
            commands.bound.dynamic.erase(state);
    lock.c.vk.CmdBindPipeline(buffer, point, pipeline);
}
VKAPI_ATTR void VKAPI_CALL cmdBindDescriptorSets(VkCommandBuffer buffer, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet* sets, uint32_t offsetCount, const uint32_t* offsets)
{
    Lock lock("vkCmdBindDescriptorSets");
    auto& c = lock.c;
    auto& commands = anywhere(c, buffer, "vkCmdBindDescriptorSets");
    c.use(commands, toHandle(layout), "the pipeline layout");
    for (uint32_t i = 0; i < count; ++i)
    {
        c.use(commands, toHandle(sets[i]), "the set");
        commands.bound.sets[first + i] = toHandle(sets[i]);
    }
    if (offsetCount)
    {
        commands.bound.dynamicOffset = offsets[0];
        const auto& part = c.sets[toHandle(sets[0])].buffer;
        if (offsets[0] % 16 || part.offset + offsets[0] + part.range > c.buffers[toHandle(part.buffer)].size)
            c.error("the uniforms at " + std::to_string(offsets[0]) + " reach past the end of their buffer or are not aligned");
        c.use(commands, toHandle(part.buffer), "the buffer of uniforms");
    }
    c.vk.CmdBindDescriptorSets(buffer, point, layout, first, count, sets, offsetCount, offsets);
}
VKAPI_ATTR void VKAPI_CALL cmdBindVertexBuffers(VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkBuffer* buffers, const VkDeviceSize* offsets)
{
    Lock lock("vkCmdBindVertexBuffers");
    auto& commands = anywhere(lock.c, buffer, "vkCmdBindVertexBuffers");
    for (uint32_t i = 0; i < count; ++i)
    {
        lock.c.use(commands, toHandle(buffers[i]), "the buffer");
        commands.bound.vertex[first + i] = toHandle(buffers[i]);
        commands.bound.vertexOffset[first + i] = offsets[i];
    }
    lock.c.vk.CmdBindVertexBuffers(buffer, first, count, buffers, offsets);
}
VKAPI_ATTR void VKAPI_CALL cmdBindIndexBuffer(VkCommandBuffer buffer, VkBuffer indices, VkDeviceSize offset, VkIndexType type)
{
    Lock lock("vkCmdBindIndexBuffer");
    auto& commands = anywhere(lock.c, buffer, "vkCmdBindIndexBuffer");
    lock.c.use(commands, toHandle(indices), "the buffer");
    commands.bound.index = toHandle(indices);
    commands.bound.indexOffset = offset;
    commands.bound.indexType = type;
    lock.c.vk.CmdBindIndexBuffer(buffer, indices, offset, type);
}
#define DYNAMIC(Name, State, Parameters, Arguments, Check)                         \
    VKAPI_ATTR void VKAPI_CALL cmdSet##Name Parameters                             \
    {                                                                              \
        Lock lock("vkCmdSet" #Name);                                               \
        auto& commands = anywhere(lock.c, buffer, "vkCmdSet" #Name);               \
        commands.bound.dynamic.insert(State);                                      \
        if (Check)                                                                 \
            lock.c.error("the value is not allowed");                              \
        lock.c.vk.CmdSet##Name Arguments;                                          \
    }
DYNAMIC(Viewport, VK_DYNAMIC_STATE_VIEWPORT, (VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkViewport* viewports), (buffer, first, count, viewports), !(viewports[0].width > 0.0f) || viewports[0].height == 0.0f)
DYNAMIC(Scissor, VK_DYNAMIC_STATE_SCISSOR, (VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkRect2D* areas), (buffer, first, count, areas), areas[0].offset.x < 0 || areas[0].offset.y < 0)
DYNAMIC(LineWidth, VK_DYNAMIC_STATE_LINE_WIDTH, (VkCommandBuffer buffer, float width), (buffer, width), !(width > 0.0f))
DYNAMIC(StencilReference, VK_DYNAMIC_STATE_STENCIL_REFERENCE, (VkCommandBuffer buffer, VkStencilFaceFlags faces, uint32_t value), (buffer, faces, value), false)
DYNAMIC(StencilCompareMask, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, (VkCommandBuffer buffer, VkStencilFaceFlags faces, uint32_t value), (buffer, faces, value), false)
DYNAMIC(StencilWriteMask, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, (VkCommandBuffer buffer, VkStencilFaceFlags faces, uint32_t value), (buffer, faces, value), false)

void checkDraw(Checker& c, CommandBufferInfo& commands, uint32_t vertexCount)
{
    ++c.draws;
    const auto& bound = commands.bound;
    const auto found = c.pipelines.find(bound.pipeline);
    if (found == c.pipelines.end())
        return c.error("no pipeline is bound");
    const auto& pipeline = found->second;
    if (pipeline.format != c.renderPasses[commands.pass].format)
        c.error("the pipeline was made for another kind of render pass");
    for (const auto state : pipeline.dynamic)
    {
        const bool isStencil = state == VK_DYNAMIC_STATE_STENCIL_REFERENCE || state == VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK || state == VK_DYNAMIC_STATE_STENCIL_WRITE_MASK;
        if (!bound.dynamic.count(state) && (!isStencil || pipeline.testsStencil) && (state != VK_DYNAMIC_STATE_LINE_WIDTH || pipeline.isLine))
            c.error("the state " + std::to_string(state) + " was never set");
    }
    for (const auto& binding : pipeline.bindings)
    {
        if (!pipeline.usedBindings.count(binding.binding))
            continue;
        if (!c.buffers.count(bound.vertex[binding.binding]))
            c.error("no vertices are bound");
        else if (vertexCount)
            c.watch(commands, bound.vertex[binding.binding], bound.vertexOffset[binding.binding], binding.stride ? VkDeviceSize(vertexCount) * binding.stride : 16, "the vertices");
    }
    if (const auto set = bound.sets[0]; set && c.sets.count(set))
        c.watch(commands, toHandle(c.sets[set].buffer.buffer), bound.dynamicOffset, 64, "the uniforms");
    if (const auto set = bound.sets[1]; set && c.sets.count(set))
    {
        const auto images = c.sets[set].images;
        if (images.size() != c.setLayouts[c.sets[set].layout])
            c.error("a texture of the set was never set");
        for (const auto& image : images)
        {
            c.use(commands, toHandle(image.imageView), "a texture");
            c.use(commands, toHandle(image.sampler), "a sampler");
            const auto view = c.views[toHandle(image.imageView)];
            c.use(commands, view.image, "the image of a texture");
            for (const auto attachment : c.framebuffers[commands.framebuffer].views)
                if (c.views[attachment].image == view.image)
                    c.error("reads a texture that it draws to");
            commands.work.push_back([&c, view, layout = image.imageLayout] {
                c.forParts(view.image, view.range, [&](ImageInfo& info, ImageInfo::Part& part) {
                    c.expectLayout(info, part, layout);
                    c.report(info, part.sync.read(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT));
                });
            });
        }
    }
}
VKAPI_ATTR void VKAPI_CALL cmdDraw(VkCommandBuffer buffer, uint32_t vertexCount, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance)
{
    Lock lock("vkCmdDraw");
    checkDraw(lock.c, lock.c.recording(buffer, "vkCmdDraw", true), firstVertex + vertexCount);
    lock.c.vk.CmdDraw(buffer, vertexCount, instances, firstVertex, firstInstance);
}
VKAPI_ATTR void VKAPI_CALL cmdDrawIndexed(VkCommandBuffer buffer, uint32_t indexCount, uint32_t instances, uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance)
{
    Lock lock("vkCmdDrawIndexed");
    auto& c = lock.c;
    auto& commands = c.recording(buffer, "vkCmdDrawIndexed", true);
    const auto& bound = commands.bound;
    uint32_t vertexCount = 0;
    if (!c.buffers.count(bound.index))
        c.error("no indices are bound");
    else
    {
        const uint32_t size = bound.indexType == VK_INDEX_TYPE_UINT16 ? 2 : 4;
        const auto offset = bound.indexOffset + VkDeviceSize(firstIndex) * size;
        c.watch(commands, bound.index, offset, VkDeviceSize(indexCount) * size, "the indices");
        if (const auto data = offset + VkDeviceSize(indexCount) * size <= c.buffers[bound.index].size ? c.mapped(bound.index) : nullptr)
        {
            for (uint32_t i = 0; i < indexCount; ++i)
            {
                uint32_t index = 0;
                std::memcpy(&index, data + offset + VkDeviceSize(i) * size, size);
                vertexCount = std::max(vertexCount, index + 1);
            }
        }
    }
    checkDraw(c, commands, vertexCount);
    c.vk.CmdDrawIndexed(buffer, indexCount, instances, firstIndex, vertexOffset, firstInstance);
}

// ------------------------------------------------------------------------------------ queue, window, lifetime

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* infos, VkFence fence)
{
    Lock lock("vkQueueSubmit");
    auto& c = lock.c;
    if (c.isLost)
        return VK_ERROR_DEVICE_LOST;
    uint32_t nothing;
    if (c.fails(&nothing, 20))
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    ++c.submissions;
    const auto serial = ++c.serial;
    Submission submission{serial, toHandle(fence), {}};
    if (c.fences[toHandle(fence)])
        c.error("the fence was not reset");
    c.fences[toHandle(fence)] = serial;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto& info = infos[i];
        for (uint32_t k = 0; k < info.waitSemaphoreCount; ++k)
        {
            const auto semaphore = toHandle(info.pWaitSemaphores[k]);
            if (!c.semaphores[semaphore])
                c.error("waits for a semaphore that nobody signals");
            c.semaphores[semaphore] = 0;
            const auto image = c.acquired.find(semaphore);
            if (image == c.acquired.end())
                continue;
            // From here on the stages that wait may use the image of the window.
            for (auto& part : c.images[image->second].parts)
            {
                const auto next = c.global.size();
                part.sync = Sync{true, true, 0, 0, info.pWaitDstStageMask[k], {{info.pWaitDstStageMask[k], ~0u}}, {}, next};
            }
            c.acquired.erase(image);
        }
        for (uint32_t k = 0; k < info.commandBufferCount; ++k)
        {
            auto& commands = c.commands[toHandle(info.pCommandBuffers[k])];
            if (commands.state != CommandBufferInfo::State::RECORDED || commands.submission)
                c.error("the command buffer is not finished or was submitted already");
            commands.submission = serial;
            for (const auto handle : commands.objects)
            {
                const auto object = c.objects.find(handle);
                if (object == c.objects.end())
                    c.error("commands use something that was destroyed");
                else
                    object->second.lastSubmission = serial;
            }
            for (std::size_t m = 0; m < commands.memory.size(); ++m)
            {
                const auto& item = commands.memory[m];
                submission.watched.push_back({item.first, item.second, c.hash(item.first, item.second), commands.memoryNames[m]});
                c.watchedBytes += item.second;
            }
            for (const auto& step : commands.work)
                step();
            commands.work.clear();
            c.call = "vkQueueSubmit";
        }
        for (uint32_t k = 0; k < info.signalSemaphoreCount; ++k)
        {
            auto& state = c.semaphores[toHandle(info.pSignalSemaphores[k])];
            if (state)
                c.error("signals a semaphore that is signaled already");
            state = 1;
        }
    }
    c.pending.push_back(std::move(submission));
    return c.vk.QueueSubmit(queue, count, infos, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL waitForFences(VkDevice device, uint32_t count, const VkFence* fences, VkBool32 all, uint64_t timeout)
{
    const auto result = checker().vk.WaitForFences(device, count, fences, all, timeout); // Without the lock, as it can take long.
    Lock lock("vkWaitForFences");
    if (lock.c.isLost)
        return VK_ERROR_DEVICE_LOST;
    for (uint32_t i = 0; result == VK_SUCCESS && i < count; ++i)
    {
        const auto serial = lock.c.fences[toHandle(fences[i])];
        if (!serial)
            lock.c.error("nobody signals the fence");
        lock.c.finish(serial);
    }
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL resetFences(VkDevice device, uint32_t count, const VkFence* fences)
{
    Lock lock("vkResetFences");
    for (uint32_t i = 0; i < count; ++i)
    {
        auto& serial = lock.c.fences[toHandle(fences[i])];
        if (serial > lock.c.completed)
            lock.c.error("the GPU has not signaled the fence yet");
        serial = 0;
    }
    return lock.c.vk.ResetFences(device, count, fences);
}
VKAPI_ATTR VkResult VKAPI_CALL deviceWaitIdle(VkDevice device)
{
    const auto result = checker().vk.DeviceWaitIdle(device);
    Lock lock("vkDeviceWaitIdle");
    if (result == VK_SUCCESS)
        lock.c.finish(lock.c.serial);
    return lock.c.isLost ? VK_ERROR_DEVICE_LOST : result;
}
VKAPI_ATTR VkResult VKAPI_CALL createSwapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks* callbacks, VkSwapchainKHR* swapchain)
{
    Lock lock("vkCreateSwapchainKHR");
    if (lock.c.fails(swapchain))
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const auto result = lock.c.vk.CreateSwapchainKHR(device, info, callbacks, swapchain);
    if (result != VK_SUCCESS)
        return result;
    lock.c.add(toHandle(*swapchain), "Swapchain");
    uint32_t count = 0;
    lock.c.vk.GetSwapchainImagesKHR(device, *swapchain, &count, nullptr);
    std::vector<VkImage> images(count);
    lock.c.vk.GetSwapchainImagesKHR(device, *swapchain, &count, images.data());
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.format = info->imageFormat;
    image.extent = {info->imageExtent.width, info->imageExtent.height, 1};
    image.mipLevels = image.arrayLayers = 1;
    for (const auto item : images)
    {
        lock.c.add(toHandle(item), "an image of the window");
        addImage(lock.c, image, toHandle(item), true);
        lock.c.swapchains[toHandle(*swapchain)].push_back(toHandle(item));
    }
    return result;
}
VKAPI_ATTR void VKAPI_CALL destroySwapchain(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* callbacks)
{
    Lock lock("vkDestroySwapchainKHR");
    lock.c.remove(toHandle(swapchain));
    const auto images = std::move(lock.c.swapchains[toHandle(swapchain)]);
    lock.c.swapchains.erase(toHandle(swapchain));
    for (const auto image : images)
    {
        // The one that replaces it can have got the same images.
        if (std::any_of(lock.c.swapchains.begin(), lock.c.swapchains.end(), [image](const auto& other) { return std::find(other.second.begin(), other.second.end(), image) != other.second.end(); }))
            continue;
        lock.c.remove(image);
        lock.c.images.erase(image);
    }
    lock.c.vk.DestroySwapchainKHR(device, swapchain, callbacks);
}
VKAPI_ATTR VkResult VKAPI_CALL acquireNextImage(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index)
{
    const auto result = checker().vk.AcquireNextImageKHR(device, swapchain, timeout, semaphore, fence, index);
    Lock lock("vkAcquireNextImageKHR");
    if (lock.c.isLost)
        return VK_ERROR_DEVICE_LOST;
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
        return result;
    if (lock.c.semaphores[toHandle(semaphore)])
        lock.c.error("the semaphore is signaled already");
    lock.c.semaphores[toHandle(semaphore)] = 1;
    lock.c.acquired[toHandle(semaphore)] = lock.c.swapchains[toHandle(swapchain)][*index];
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL queuePresent(VkQueue queue, const VkPresentInfoKHR* info)
{
    {
        Lock lock("vkQueuePresentKHR");
        auto& c = lock.c;
        if (c.isLost)
            return VK_ERROR_DEVICE_LOST;
        for (uint32_t i = 0; i < info->waitSemaphoreCount; ++i)
        {
            auto& state = c.semaphores[toHandle(info->pWaitSemaphores[i])];
            if (!state)
                c.error("waits for a semaphore that nobody signals");
            state = 0;
        }
        auto& image = c.images[c.swapchains[toHandle(info->pSwapchains[0])][info->pImageIndices[0]]];
        c.expectLayout(image, image.parts[0], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    return checker().vk.QueuePresentKHR(queue, info);
}
VKAPI_ATTR void VKAPI_CALL destroyDevice(VkDevice device, const VkAllocationCallbacks* callbacks)
{
    Lock lock("vkDestroyDevice");
    auto& c = lock.c;
    c.isLost = false;
    std::map<std::string, int> left;
    for (const auto& object : c.objects)
        ++left[object.second.type];
    for (const auto& item : left)
        c.error(std::to_string(item.second) + " times " + item.first + " was never destroyed");
    c.vk.DestroyDevice(device, callbacks);
    const auto vk = c.vk;
    c.objects.clear();
    c.memories.clear();
    c.buffers.clear();
    c.images.clear();
    c.views.clear();
    c.renderPasses.clear();
    c.framebuffers.clear();
    c.pipelines.clear();
    c.sets.clear();
    c.setLayouts.clear();
    c.pools.clear();
    c.commands.clear();
    c.semaphores.clear();
    c.fences.clear();
    c.swapchains.clear();
    c.acquired.clear();
    c.global.clear();
    c.pending.clear();
    c.completed = c.serial;
}

} // namespace

void VKChecker::intercept(VKFunctions& vk)
{
    checker().vk = vk;
#define CREATED(Name) vk.Create##Name = create##Name; vk.Destroy##Name = destroy##Name;
    CREATED(Buffer) CREATED(Image) CREATED(ImageView) CREATED(Sampler) CREATED(ShaderModule) CREATED(RenderPass) CREATED(Framebuffer) CREATED(DescriptorSetLayout)
    CREATED(DescriptorPool) CREATED(PipelineLayout) CREATED(PipelineCache) CREATED(Fence) CREATED(Semaphore) CREATED(CommandPool)
#undef CREATED
    vk.CreateGraphicsPipelines = createGraphicsPipelines;
    vk.DestroyPipeline = destroyPipeline;
    vk.AllocateMemory = allocateMemory;
    vk.FreeMemory = freeMemory;
    vk.MapMemory = mapMemory;
    vk.BindBufferMemory = bindBufferMemory;
    vk.BindImageMemory = bindImageMemory;
    vk.AllocateDescriptorSets = allocateDescriptorSets;
    vk.UpdateDescriptorSets = updateDescriptorSets;
    vk.AllocateCommandBuffers = allocateCommandBuffers;
    vk.ResetCommandPool = resetCommandPool;
    vk.BeginCommandBuffer = beginCommandBuffer;
    vk.EndCommandBuffer = endCommandBuffer;
    vk.CmdPipelineBarrier = cmdPipelineBarrier;
    vk.CmdCopyBufferToImage = cmdCopyBufferToImage;
    vk.CmdCopyImageToBuffer = cmdCopyImageToBuffer;
    vk.CmdCopyImage = cmdCopyImage;
    vk.CmdBlitImage = cmdBlitImage;
    vk.CmdClearColorImage = cmdClearColorImage;
    vk.CmdClearDepthStencilImage = cmdClearDepthStencilImage;
    vk.CmdBeginRenderPass = cmdBeginRenderPass;
    vk.CmdEndRenderPass = cmdEndRenderPass;
    vk.CmdClearAttachments = cmdClearAttachments;
    vk.CmdBindPipeline = cmdBindPipeline;
    vk.CmdBindDescriptorSets = cmdBindDescriptorSets;
    vk.CmdBindVertexBuffers = cmdBindVertexBuffers;
    vk.CmdBindIndexBuffer = cmdBindIndexBuffer;
    vk.CmdSetViewport = cmdSetViewport;
    vk.CmdSetScissor = cmdSetScissor;
    vk.CmdSetLineWidth = cmdSetLineWidth;
    vk.CmdSetStencilReference = cmdSetStencilReference;
    vk.CmdSetStencilCompareMask = cmdSetStencilCompareMask;
    vk.CmdSetStencilWriteMask = cmdSetStencilWriteMask;
    vk.CmdDraw = cmdDraw;
    vk.CmdDrawIndexed = cmdDrawIndexed;
    vk.QueueSubmit = queueSubmit;
    vk.WaitForFences = waitForFences;
    vk.ResetFences = resetFences;
    vk.DeviceWaitIdle = deviceWaitIdle;
    vk.CreateSwapchainKHR = createSwapchain;
    vk.DestroySwapchainKHR = destroySwapchain;
    vk.AcquireNextImageKHR = acquireNextImage;
    vk.QueuePresentKHR = queuePresent;
    vk.DestroyDevice = destroyDevice;
}

namespace {

/** How long the calls that can wait for the GPU or the display take. Watches nothing else, so it does not slow the rest down. */
struct WaitTimes
{
    struct Call
    {
        double total = 0;
        uint64_t count = 0;
    };
    VKFunctions vk;
    Call fences, acquire, present, submit;

    template <typename F>
    static auto measure(Call& call, F&& function)
    {
        const auto begin = std::chrono::steady_clock::now();
        const auto result = function();
        call.total += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
        ++call.count;
        return result;
    }
    ~WaitTimes()
    {
        const auto average = [](const Call& call) { return call.count ? call.total / call.count : 0; };
        printf("waits per call, us: fences=%.1f acquire=%.1f present=%.1f submit=%.1f | frames=%llu\n", average(fences), average(acquire), average(present), average(submit), static_cast<unsigned long long>(present.count));
        fflush(stdout);
    }
};

WaitTimes& waitTimes()
{
    static WaitTimes times;
    return times;
}

VKAPI_ATTR VkResult VKAPI_CALL measuredWaitForFences(VkDevice device, uint32_t count, const VkFence* fences, VkBool32 all, uint64_t timeout)
{
    return WaitTimes::measure(waitTimes().fences, [&] { return waitTimes().vk.WaitForFences(device, count, fences, all, timeout); });
}

VKAPI_ATTR VkResult VKAPI_CALL measuredAcquireNextImage(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index)
{
    return WaitTimes::measure(waitTimes().acquire, [&] { return waitTimes().vk.AcquireNextImageKHR(device, swapchain, timeout, semaphore, fence, index); });
}

VKAPI_ATTR VkResult VKAPI_CALL measuredQueuePresent(VkQueue queue, const VkPresentInfoKHR* info)
{
    return WaitTimes::measure(waitTimes().present, [&] { return waitTimes().vk.QueuePresentKHR(queue, info); });
}

VKAPI_ATTR VkResult VKAPI_CALL measuredQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* infos, VkFence fence)
{
    return WaitTimes::measure(waitTimes().submit, [&] { return waitTimes().vk.QueueSubmit(queue, count, infos, fence); });
}

/** As if the driver did not offer to show images immediately. */
VKAPI_ATTR VkResult VKAPI_CALL presentModesWithoutImmediate(VkPhysicalDevice device, VkSurfaceKHR surface, uint32_t* count, VkPresentModeKHR* modes)
{
    const auto result = waitTimes().vk.GetPhysicalDeviceSurfacePresentModesKHR(device, surface, count, modes);
    if (modes)
        std::replace(modes, modes + *count, VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_FIFO_KHR);
    return result;
}

void measureWaits(VKFunctions& vk)
{
    waitTimes().vk = vk;
    if (getenv("CC_GOLDEN_VULKAN_MAILBOX"))
        vk.GetPhysicalDeviceSurfacePresentModesKHR = presentModesWithoutImmediate;
    vk.WaitForFences = measuredWaitForFences;
    vk.AcquireNextImageKHR = measuredAcquireNextImage;
    vk.QueuePresentKHR = measuredQueuePresent;
    vk.QueueSubmit = measuredQueueSubmit;
}

}

void VKChecker::configure(bool allowsSoftware, int failingStep, bool checks, bool drawsUpright, bool isMinimal)
{
    auto& options = VKContext::testOptions();
    options.allowsSoftware = allowsSoftware;
    options.failingStep = failingStep;
    options.intercept = checks ? intercept : getenv("CC_GOLDEN_VULKAN_WAITS") ? measureWaits : nullptr;
    options.usesReadableMemory = checks;
    options.drawsUpright = drawsUpright;
    options.isMinimal = isMinimal;
}

void VKChecker::loseDevice(RenderExecutor& executor)
{
    if (!VKContext::testOptions().intercept)
        return dynamic_cast<VKExecutor&>(executor).simulateDeviceLoss();
    std::lock_guard<std::mutex> guard(checker().mutex);
    checker().isLost = true;
}

void VKChecker::failSometimes(uint32_t interval, uint32_t seed)
{
    std::lock_guard<std::mutex> guard(checker().mutex);
    checker().failureInterval = interval;
    checker().random.seed(seed + 1);
}

std::vector<std::string> VKChecker::takeErrors()
{
    std::lock_guard<std::mutex> guard(checker().mutex);
    return std::exchange(checker().errors, {});
}

std::map<std::string, int> VKChecker::countObjects()
{
    auto& c = checker();
    std::lock_guard<std::mutex> guard(c.mutex);
    std::map<std::string, int> result;
    for (const auto& object : c.objects)
        ++result[std::string("Vulkan ") + object.second.type];
    for (const auto& memory : c.memories)
        result["Vulkan KiB of memory"] += static_cast<int>(memory.second.size / 1024);
    return result;
}

std::string VKChecker::describeResources(RenderExecutor& executor)
{
    const auto statistics = dynamic_cast<VKExecutor&>(executor).statistics();
    const auto memory = [](const char* name, const VKMemoryStatistics& item) {
        return std::string(name) + " " + std::to_string(item.usedBytes / 1024) + "/" + std::to_string(item.allocatedBytes / 1024) + " KiB, ";
    };
    return memory("images", statistics.images) + memory("drawing", statistics.drawing) + memory("staging", statistics.staging) + memory("readback", statistics.readback) + std::to_string(statistics.pipelines.pipelines) + " pipelines, "
        + std::to_string(statistics.pipelines.created) + " created in " + std::to_string(statistics.pipelines.creationMicroseconds) + " us, longest " + std::to_string(statistics.pipelines.longestMicroseconds) + " us, "
        + std::to_string(statistics.descriptorSets) + " descriptor sets, " + std::to_string(statistics.submissions) + " submissions, " + std::to_string(statistics.renderPasses) + " render passes";
}

std::string VKChecker::describeWork()
{
    auto& c = checker();
    std::lock_guard<std::mutex> guard(c.mutex);
    return std::to_string(c.calls) + " calls, " + std::to_string(c.submissions) + " submissions, " + std::to_string(c.passes) + " render passes, " + std::to_string(c.draws) + " draws, " + std::to_string(c.barriers) + " barriers, "
        + std::to_string(c.copies) + " copies, " + std::to_string(c.watchedBytes / 1024 / 1024) + " MB of memory watched, " + std::to_string(c.objects.size()) + " objects now";
}

#endif
