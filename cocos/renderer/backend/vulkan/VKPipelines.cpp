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
#include "platform/CCPlatformConfig.h"
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
#include <windows.h>
#endif

#include "VKPipelines.h"

#include "VKConversions.h"

#include <chrono>
#include <cstdio>

CC_BACKEND_BEGIN

namespace {

constexpr char CACHE_MAGIC[8] = {'C', 'C', 'V', 'K', 'P', 'C', '0', '1'};

uint64_t checksum(const std::string& data)
{
    uint64_t hash = 14695981039346656037ull;
    for (const char c : data)
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return hash;
}

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
std::wstring toNative(const std::string& path)
{
    const int length = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring result(static_cast<std::size_t>(length > 0 ? length : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, result.data(), length);
    return result;
}
FILE* openFile(const std::string& path, const wchar_t* mode)
{
    FILE* file = nullptr;
    return _wfopen_s(&file, toNative(path).c_str(), mode) == 0 ? file : nullptr;
}
bool replaceFile(const std::string& from, const std::string& to)
{
    return MoveFileExW(toNative(from).c_str(), toNative(to).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}
#define CC_FILE_MODE(mode) L##mode
#else
FILE* openFile(const std::string& path, const char* mode)
{
    return std::fopen(path.c_str(), mode);
}
bool replaceFile(const std::string& from, const std::string& to)
{
    return std::rename(from.c_str(), to.c_str()) == 0;
}
#define CC_FILE_MODE(mode) mode
#endif

bool readWhole(const std::string& path, std::string& data)
{
    const auto file = openFile(path, CC_FILE_MODE("rb"));
    if (!file)
        return false;
    char buffer[16 * 1024];
    for (std::size_t count; (count = std::fread(buffer, 1, sizeof(buffer), file)) > 0;)
        data.append(buffer, count);
    std::fclose(file);
    return true;
}

} // namespace

std::string VKPipelines::wrapCache(const std::string& data)
{
    const uint64_t numbers[2] = {data.size(), checksum(data)};
    std::string file(CACHE_MAGIC, sizeof(CACHE_MAGIC));
    file.append(reinterpret_cast<const char*>(numbers), sizeof(numbers));
    return file + data;
}

bool VKPipelines::unwrapCache(const std::string& file, std::string& data)
{
    uint64_t numbers[2];
    constexpr std::size_t HEAD = sizeof(CACHE_MAGIC) + sizeof(numbers);
    if (file.size() < HEAD || std::memcmp(file.data(), CACHE_MAGIC, sizeof(CACHE_MAGIC)) != 0)
        return false;
    std::memcpy(numbers, file.data() + sizeof(CACHE_MAGIC), sizeof(numbers));
    if (file.size() - HEAD != numbers[0])
        return false;
    data = file.substr(HEAD);
    return checksum(data) == numbers[1];
}

bool VKPipelines::isCacheUsable(const std::string& data) const
{
    // Drivers have to check this as well, but not all of them do.
    VkPipelineCacheHeaderVersionOne head;
    if (data.size() < sizeof(head))
        return false;
    std::memcpy(&head, data.data(), sizeof(head));
    const auto& properties = _context.properties();
    return head.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && head.vendorID == properties.vendorID && head.deviceID == properties.deviceID && std::memcmp(head.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

bool VKPipelines::create(const std::string& cachePath)
{
    _cachePath = cachePath;
    _savedCount = _statistics.created;
    std::string file, data;
    if (_cachePath.empty() || !readWhole(_cachePath, file) || !unwrapCache(file, data) || !isCacheUsable(data))
        data.clear();
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = data.size();
    info.pInitialData = data.data();
    if (created(_context.vk().CreatePipelineCache(_context.device(), &info, nullptr, &_cache), _cache) == VK_SUCCESS)
        return true;
    info.initialDataSize = 0;
    return created(_context.vk().CreatePipelineCache(_context.device(), &info, nullptr, &_cache), _cache) == VK_SUCCESS;
}

void VKPipelines::save()
{
    if (_cachePath.empty() || !_cache || _savedCount == _statistics.created)
        return;
    std::size_t size = 0;
    if (_context.vk().GetPipelineCacheData(_context.device(), _cache, &size, nullptr) != VK_SUCCESS || !size)
        return;
    std::string data(size, '\0');
    if (_context.vk().GetPipelineCacheData(_context.device(), _cache, &size, data.data()) != VK_SUCCESS)
        return;
    data.resize(size);
    const auto content = wrapCache(data);
    // Written to another file first, so there is never a half of one.
    const auto temporary = _cachePath + ".tmp";
    const auto file = openFile(temporary, CC_FILE_MODE("wb"));
    if (!file)
        return;
    const bool isWritten = std::fwrite(content.data(), 1, content.size(), file) == content.size();
    if ((std::fclose(file) == 0) && isWritten && replaceFile(temporary, _cachePath))
        _savedCount = _statistics.created;
}

void VKPipelines::destroyPasses()
{
    const auto& vk = _context.vk();
    const auto device = _context.device();
    for (const auto& item : _pipelines)
        if (item.second)
            vk.DestroyPipeline(device, item.second, nullptr);
    for (const auto& item : _framebuffers)
        vk.DestroyFramebuffer(device, item.second, nullptr);
    for (const auto& item : _renderPasses)
        vk.DestroyRenderPass(device, item.second, nullptr);
    _pipelines.clear();
    _framebuffers.clear();
    _renderPasses.clear();
    collect(UINT64_MAX);
}

void VKPipelines::destroy()
{
    destroyPasses();
    if (_cache)
        _context.vk().DestroyPipelineCache(_context.device(), _cache, nullptr);
    _cache = VK_NULL_HANDLE;
}

void VKPipelines::setReadsTexturesInVertexShaders()
{
    if (_readsTexturesInVertexShaders)
        return;
    _readsTexturesInVertexShaders = true;
    _context.vk().DeviceWaitIdle(_context.device());
    destroyPasses();
}

VkRenderPass VKPipelines::renderPass(const VKPassKey& key)
{
    const auto known = _renderPasses.find(key);
    if (known != _renderPasses.end())
        return known->second;

    const bool hasColor = key.format.color != VK_FORMAT_UNDEFINED, hasDepth = key.format.depthStencil != VK_FORMAT_UNDEFINED;
    const bool isSmooth = hasColor && key.format.samples != VK_SAMPLE_COUNT_1_BIT;
    VkAttachmentDescription attachments[3]{};
    VkAttachmentReference color{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, depth{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL}, resolved = color;
    uint32_t count = 0;
    if (hasColor)
    {
        auto& item = attachments[count];
        item.format = key.format.color;
        item.samples = key.format.samples;
        item.loadOp = key.colorLoad;
        item.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        item.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        item.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        item.initialLayout = key.colorBefore;
        item.finalLayout = key.colorAfter;
        color.attachment = count++;
    }
    if (hasDepth)
    {
        auto& item = attachments[count];
        item.format = key.format.depthStencil;
        item.samples = key.format.samples;
        item.loadOp = key.depthLoad;
        item.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        item.stencilLoadOp = key.stencilLoad;
        item.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
        item.initialLayout = key.depthStencilBefore;
        item.finalLayout = key.depthStencilAfter;
        depth.attachment = count++;
    }
    if (isSmooth)
    {
        auto& item = attachments[count];
        item.format = key.format.color;
        item.samples = VK_SAMPLE_COUNT_1_BIT;
        item.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        item.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        item.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        item.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        item.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        item.finalLayout = key.colorAfter;
        resolved.attachment = count++;
    }

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = hasColor ? 1 : 0;
    subpass.pColorAttachments = &color;
    subpass.pResolveAttachments = isSmooth ? &resolved : nullptr;
    subpass.pDepthStencilAttachment = hasDepth ? &depth : nullptr;

    // What was drawn or copied before is finished before this pass uses it, and the other way round. Passes with the same
    // format all have the same dependencies, otherwise they could not share pipelines.
    constexpr VkPipelineStageFlags TESTS = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkAccessFlags ATTACHMENT_WRITES = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    constexpr VkAccessFlags ATTACHMENT_ACCESS = ATTACHMENT_WRITES | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    const VkPipelineStageFlags reading = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | (_readsTexturesInVertexShaders ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT : 0);
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | TESTS | reading | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[0].srcAccessMask = ATTACHMENT_WRITES | VK_ACCESS_TRANSFER_WRITE_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | TESTS | reading;
    dependencies[0].dstAccessMask = ATTACHMENT_ACCESS | VK_ACCESS_SHADER_READ_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | TESTS;
    dependencies[1].srcAccessMask = ATTACHMENT_WRITES;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | TESTS | reading | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[1].dstAccessMask = ATTACHMENT_ACCESS | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = count;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    if (_context.vk().CreateRenderPass(_context.device(), &info, nullptr, &renderPass) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    _renderPasses.emplace(key, renderPass);
    return renderPass;
}

void VKPipelines::setView(VKFramebufferKey& key, uint32_t index, VkImageView view)
{
    static_assert(sizeof(view) == sizeof(key.views[0]));
    std::memcpy(key.views[index], &view, sizeof(view));
}

VkFramebuffer VKPipelines::framebuffer(const VKFramebufferKey& key, const VKPassFormat& format)
{
    const auto known = _framebuffers.find(key);
    if (known != _framebuffers.end())
        return known->second;

    // Any pass of this format will do.
    VKPassKey pass{format, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkImageView views[3];
    uint32_t count = 0;
    for (const auto& words : key.views)
    {
        VkImageView view;
        std::memcpy(&view, words, sizeof(view));
        if (view)
            views[count++] = view;
    }
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = renderPass(pass);
    info.attachmentCount = count;
    info.pAttachments = views;
    info.width = key.width;
    info.height = key.height;
    info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    if (!info.renderPass || _context.vk().CreateFramebuffer(_context.device(), &info, nullptr, &framebuffer) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    _framebuffers.emplace(key, framebuffer);
    return framebuffer;
}

VkPipeline VKPipelines::pipeline(const VKPipelineKey& key, const VKProgramStages& program, const VertexLayoutData* layout)
{
    const auto known = _pipelines.find(key);
    if (known != _pipelines.end())
        return known->second;
    const auto begin = std::chrono::steady_clock::now();

    // cc_DrawsPoints and cc_ConvertsDepth, see GlslEmitter.cpp of tools/ccshader.
    const VkBool32 values[] = {key.primitive == PrimitiveType::POINT, !_context.features().depthClipControl};
    const VkSpecializationMapEntry entries[] = {{0, 0, sizeof(VkBool32)}, {1, sizeof(VkBool32), sizeof(VkBool32)}};
    const VkSpecializationInfo constants{2, entries, sizeof(values), values};
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (auto& stage : stages)
    {
        const bool isVertex = &stage == stages;
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = isVertex ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stage.module = isVertex ? program.vertex : program.fragment;
        stage.pName = "main";
        stage.pSpecializationInfo = isVertex ? &constants : nullptr;
    }

    VkVertexInputBindingDescription bindings[2]{};
    bindings[0].stride = layout ? layout->stride : 0;
    bindings[0].inputRate = layout && layout->stepMode == VertexStepMode::INSTANCE ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
    bindings[1].binding = DEFAULTS_BINDING; // A stride of 0: every vertex gets the same.
    std::vector<VkVertexInputAttributeDescription> attributes;
    for (const uint32_t location : program.locations)
    {
        VkVertexInputAttributeDescription attribute{location, DEFAULTS_BINDING, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
        for (uint32_t i = 0; layout && i < layout->attributeCount; ++i)
        {
            const auto& source = layout->attributes[i];
            const auto format = toVK(source.format, source.normalized != 0);
            if (source.index == location && format != VK_FORMAT_UNDEFINED && _context.supportsVertexFormat(format))
                attribute = {location, 0, format, source.offset};
        }
        attributes.push_back(attribute);
    }
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 2;
    input.pVertexBindingDescriptions = bindings;
    input.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributes.size());
    input.pVertexAttributeDescriptions = attributes.data();

    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = toVK(key.primitive);
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT};
    clip.negativeOneToOne = VK_TRUE;
    if (_context.features().depthClipControl)
        viewport.pNext = &clip;

    VkPipelineRasterizationStateCreateInfo rasterization{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterization.polygonMode = VK_POLYGON_MODE_FILL;
    rasterization.cullMode = key.cull;
    rasterization.frontFace = key.frontFace;
    rasterization.lineWidth = 1.0f;
    VkPipelineRasterizationLineStateCreateInfoEXT lines{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT};
    const bool drawsLines = key.primitive == PrimitiveType::LINE || key.primitive == PrimitiveType::LINE_STRIP;
    if (drawsLines && _context.features().bresenhamLines && key.pass.samples == VK_SAMPLE_COUNT_1_BIT)
    {
        lines.lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_BRESENHAM_EXT;
        rasterization.pNext = &lines;
    }

    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = key.pass.samples;

    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = key.testsDepth;
    depth.depthWriteEnable = key.writesDepth;
    depth.depthCompareOp = toVK(key.depthCompare);
    depth.stencilTestEnable = key.testsStencil;
    const auto side = [](const VKPipelineKey::Stencil& stencil) { return VkStencilOpState{toVK(stencil.fail), toVK(stencil.pass), toVK(stencil.depthFail), toVK(stencil.compare), 0, 0, 0}; };
    depth.front = side(key.front);
    depth.back = side(key.back);

    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = key.blends;
    blend.srcColorBlendFactor = toVK(key.sourceRGB);
    blend.dstColorBlendFactor = toVK(key.destinationRGB);
    blend.colorBlendOp = toVK(key.rgbOperation);
    blend.srcAlphaBlendFactor = toVK(key.sourceAlpha);
    blend.dstAlphaBlendFactor = toVK(key.destinationAlpha);
    blend.alphaBlendOp = toVK(key.alphaOperation);
    blend.colorWriteMask = key.writeMask; // Both use the same bits for the channels.
    static_assert(static_cast<uint32_t>(ColorWriteMask::RED) == VK_COLOR_COMPONENT_R_BIT && static_cast<uint32_t>(ColorWriteMask::ALPHA) == VK_COLOR_COMPONENT_A_BIT);
    VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blending.attachmentCount = key.pass.color != VK_FORMAT_UNDEFINED ? 1 : 0;
    blending.pAttachments = &blend;

    const VkDynamicState changing[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_LINE_WIDTH};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<uint32_t>(std::size(changing)) - (drawsLines ? 0 : 1);
    dynamic.pDynamicStates = changing;

    VKPassKey pass{key.pass, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &rasterization;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamic;
    info.layout = program.layout;
    info.renderPass = renderPass(pass);
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto result = info.renderPass ? _context.vk().CreateGraphicsPipelines(_context.device(), _cache, 1, &info, nullptr, &pipeline) : VK_ERROR_OUT_OF_HOST_MEMORY;
    if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
        return VK_NULL_HANDLE; // The next draw tries again.
    if (result != VK_SUCCESS)
        pipeline = VK_NULL_HANDLE;
    _pipelines.emplace(key, pipeline);

    const auto time = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count());
    ++_statistics.created;
    _statistics.creationMicroseconds += time;
    _statistics.longestMicroseconds = std::max(_statistics.longestMicroseconds, time);
    return pipeline;
}

void VKPipelines::retireView(VkImageView view, uint64_t serial)
{
    for (auto item = _framebuffers.begin(); item != _framebuffers.end();)
    {
        const auto& views = item->first.views;
        const bool isUsed = std::any_of(std::begin(views), std::end(views), [view](const uint32_t(&words)[2]) { return std::memcmp(words, &view, sizeof(view)) == 0; });
        if (isUsed)
            _retiredFramebuffers.add(serial, item->second);
        item = isUsed ? _framebuffers.erase(item) : std::next(item);
    }
}

void VKPipelines::retireProgram(uint32_t program, uint64_t serial)
{
    for (auto item = _pipelines.begin(); item != _pipelines.end();)
    {
        const bool isUsed = item->first.program == program;
        if (isUsed && item->second)
            _retiredPipelines.add(serial, item->second);
        item = isUsed ? _pipelines.erase(item) : std::next(item);
    }
}

void VKPipelines::collect(uint64_t completed)
{
    _retiredFramebuffers.collect(completed, [this](VkFramebuffer item) { _context.vk().DestroyFramebuffer(_context.device(), item, nullptr); });
    _retiredPipelines.collect(completed, [this](VkPipeline item) { _context.vk().DestroyPipeline(_context.device(), item, nullptr); });
}

VKPipelines::Statistics VKPipelines::statistics() const
{
    auto result = _statistics;
    result.pipelines = static_cast<uint32_t>(_pipelines.size());
    result.renderPasses = static_cast<uint32_t>(_renderPasses.size());
    result.framebuffers = static_cast<uint32_t>(_framebuffers.size());
    return result;
}

CC_BACKEND_END
