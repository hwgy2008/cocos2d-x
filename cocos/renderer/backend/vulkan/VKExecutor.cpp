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
#include "VKExecutor.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>

CC_BACKEND_BEGIN

namespace {

constexpr uint32_t DRAWING_BLOCK_SIZE = 4 * 1024 * 1024;
constexpr uint32_t STAGING_BLOCK_SIZE = 4 * 1024 * 1024;
constexpr uint32_t READBACK_BLOCK_SIZE = 1024 * 1024;
constexpr uint32_t UNIFORM_SLICE_SIZE = 256 * 1024;
constexpr uint32_t RETRY_INTERVAL = 60; ///< Frames until the device is set up again if that has failed.
constexpr uint64_t STAGED_BYTES_LIMIT = 16 * 1024 * 1024; ///< Then uploads are submitted, so that their memory is used again.

constexpr VkClearColorValue TRANSPARENT_BLACK{};
constexpr VkClearColorValue OPAQUE_BLACK{{0.0f, 0.0f, 0.0f, 1.0f}};

// The types OpenGL uses to describe uniforms, which the main thread knows them by.
constexpr uint32_t GL_TYPE_FLOAT = 0x1406, GL_TYPE_INT = 0x1404, GL_TYPE_BOOL = 0x8B56;

struct TypeDescription
{
    const char* name;
    uint32_t columns, rows, glType;
};
constexpr TypeDescription TYPES[] = {
    {"float", 1, 1, GL_TYPE_FLOAT}, {"vec2", 1, 2, 0x8B50}, {"vec3", 1, 3, 0x8B51}, {"vec4", 1, 4, 0x8B52},
    {"int", 1, 1, GL_TYPE_INT}, {"ivec2", 1, 2, 0x8B53}, {"ivec3", 1, 3, 0x8B54}, {"ivec4", 1, 4, 0x8B55},
    {"bool", 1, 1, GL_TYPE_BOOL}, {"bvec2", 1, 2, 0x8B57}, {"bvec3", 1, 3, 0x8B58}, {"bvec4", 1, 4, 0x8B59},
    {"mat2", 2, 2, 0x8B5A}, {"mat3", 3, 3, 0x8B5B}, {"mat4", 4, 4, 0x8B5C},
    {"sampler2D", 1, 0, 0x8B5E}, {"samplerCube", 1, 0, 0x8B60}};

const TypeDescription& describeType(const std::string& name)
{
    return *std::find_if(std::begin(TYPES), std::end(TYPES) - 1, [&name](const TypeDescription& type) { return name == type.name; });
}

bool isUsed(const ccshader::PackagedUniform& uniform)
{
    return !uniform.vertexName.empty() || !uniform.fragmentName.empty();
}

/**
 * Describes a program the way OpenGL does: the values of uniforms lie one after the other, and textures are uniforms too.
 * The location of a uniform is its position in the package, textures come after all others.
 */
void reflect(const ccshader::PackagedProgram& program, ProgramReflection& reflection)
{
    uint32_t bytes = 0;
    const auto add = [&](const ccshader::PackagedUniform& uniform, std::size_t location) {
        const auto& type = describeType(uniform.type);
        UniformInfo info;
        info.count = static_cast<int>(uniform.count);
        info.location = static_cast<int>(location);
        info.type = type.glType;
        info.isArray = uniform.isArray != 0;
        info.size = type.columns * type.rows * 4;
        info.bufferOffset = info.size ? bytes : 0;
        bytes += info.size * uniform.count;
        if (isUsed(uniform))
            reflection.vertexUniforms.emplace_back(uniform.name, info);
    };
    for (std::size_t i = 0; i < program.uniforms.size(); ++i)
        add(program.uniforms[i], i);
    for (std::size_t i = 0; i < program.samplers.size(); ++i)
        add(program.samplers[i], program.uniforms.size() + i);
    reflection.vertexUniformBytes = bytes;
    for (const auto& item : program.attributes)
    {
        if (!item.isUsed)
            continue;
        const auto& type = describeType(item.type);
        AttributeBindInfo attribute;
        attribute.attributeName = item.name;
        attribute.location = static_cast<int>(item.location);
        attribute.type = static_cast<int>(type.glType);
        attribute.size = static_cast<int>(type.columns * type.rows * 4);
        reflection.attributes.push_back(std::move(attribute));
    }
    reflection.linked = true;
}

/** What to tell the game about a program that was not built ahead. */
std::string describeMissing(const ProgramSource& source)
{
    return "Vulkan needs programs that were built by tools/ccshader, and no package contains this one. Put its shaders into files of the resource folder. "
           "If they are there, name the vertex shader or the macros in a comment, see tools/ccshader/README.md. The fragment shader is:\n"
        + source.fragment;
}

} // namespace

VKExecutor::VKExecutor(ExecutorReports& reports, std::shared_ptr<VKContext> context, Options options)
: CommonExecutor(reports)
, _context(std::move(context))
, _options(std::move(options))
{
    if (!createObjects())
        destroyObjects();
}

VKExecutor::~VKExecutor()
{
    if (_pipelines && !_isLost)
        _pipelines->save();
    destroyObjects();
}

bool VKExecutor::createObjects()
{
    auto& context = *_context;
    _isLost = false;
    _frames = std::make_unique<VKFrames>(context);
    _imagePool = std::make_unique<VKImagePool>(context);
    _pipelines = std::make_unique<VKPipelines>(context);
    _descriptors = std::make_unique<VKDescriptors>(context);
    _drawingPool = std::make_unique<VKBufferPool>(context, VKBufferPool::Purpose::DRAWING, DRAWING_BLOCK_SIZE, [this](VkBuffer buffer) { _descriptors->retireBuffer(buffer, _frames->serial()); });
    _stagingPool = std::make_unique<VKBufferPool>(context, VKBufferPool::Purpose::STAGING, STAGING_BLOCK_SIZE);
    _readbackPool = std::make_unique<VKBufferPool>(context, VKBufferPool::Purpose::READBACK, READBACK_BLOCK_SIZE);
    _swapchain = std::make_unique<VKSwapchain>(context, *_frames, [this](VkImageView view) { _pipelines->retireView(view, _frames->serial()); });
    _swapchain->setWindow(dynamic_cast<VKWindow*>(_surface));

    _attributeDefaults = _drawingPool->allocate(4 * sizeof(float), 16);
    if (!_frames->create() || !_pipelines->create(_options.pipelineCachePath) || !_descriptors->create() || !_attributeDefaults.isValid())
    {
        errorOnce("Vulkan ran out of memory while starting, nothing is drawn");
        return false;
    }
    const float defaults[] = {0.0f, 0.0f, 0.0f, 1.0f};
    std::memcpy(_attributeDefaults.memory, defaults, sizeof(defaults));

    for (std::size_t i = 0; i < _placeholders.size(); ++i)
    {
        auto& texture = _placeholders[i];
        texture = Texture();
        texture.type = i == 0 ? TextureType::TEXTURE_2D : TextureType::TEXTURE_CUBE;
        texture.format = PixelFormat::RGBA8888;
        texture.pixels = describePixelFormat(texture.format, context);
        texture.width = texture.height = 1;
        if (!ensureImage(texture, 1, false))
        {
            errorOnce("Vulkan ran out of memory while starting, nothing is drawn");
            return false;
        }
        clearImage(texture, OPAQUE_BLACK);
    }
    return true;
}

void VKExecutor::destroyObjects()
{
    if (!_frames)
        return;
    const auto& vk = _context->vk();
    const auto device = _context->device();
    vk.DeviceWaitIdle(device); // Returns at once if the device is lost.
    _frames->abandon();

    const auto destroyImage = [&](const RetiredImage& item) {
        for (const auto view : item.views)
            if (view)
                vk.DestroyImageView(device, view, nullptr);
        vk.DestroyImage(device, item.image, nullptr);
    };
    _textures.forEach([this](Texture& texture) { retireImage(texture); });
    for (auto& texture : _placeholders)
        retireImage(texture);
    for (const auto attachment : {&_windowDepth, &_windowSmooth, &_windowSubstitute})
        retireAttachment(*attachment);
    _retiredImages.collect(UINT64_MAX, destroyImage);
    const auto destroyShaders = [&](const std::array<VkShaderModule, 2>& modules) {
        for (const auto module : modules)
            vk.DestroyShaderModule(device, module, nullptr);
    };
    _programs.forEach([&](Program& program) { destroyShaders({program.stages.vertex, program.stages.fragment}); });
    _retiredShaders.collect(UINT64_MAX, destroyShaders);
    forgetResources();
    _retiredDrawing.clear();
    _retiredStaging.clear();

    _swapchain.reset();
    _readbackPool.reset();
    _stagingPool.reset();
    _drawingPool.reset();
    _descriptors.reset();
    _pipelines.reset();
    _imagePool.reset();
    _frames.reset();

    _uploads.clear();
    _stagedBytes = 0;
    _uniforms = VKSlice();
    _attributeDefaults = VKSlice();
    _isWindowPrepared = _isWindowDrawn = _isWindowDepthUsed = _waitsForWindow = false;
    _bound = Bound();
    _lastState = nullptr;
    _lastTextures = VK_NULL_HANDLE;
}

void VKExecutor::recover()
{
    // The same as when OpenGL loses its context: everything is gone, and the main thread creates it again.
    std::string problem;
    destroyObjects();
    _isLost = false;
    if (!_context->recreateDevice(problem))
        return errorOnce("the graphics device was lost and cannot be used again, nothing is drawn: " + problem);
    if (!createObjects())
        return destroyObjects();
    forgetErrors();
    error("the graphics device was lost and was set up again");
    RenderExecutor::onContextLost();
}

void VKExecutor::onContextLost()
{
    destroyObjects();
    if (!createObjects())
        destroyObjects();
    RenderExecutor::onContextLost();
}

void VKExecutor::checkDevice()
{
    if (isUsable())
        check(_context->vk().DeviceWaitIdle(_context->device()), "waiting for the GPU");
    if (!isUsable())
        recover();
}

void VKExecutor::check(VkResult result, const char* operation)
{
    if (result == VK_SUCCESS)
        return;
    if (result == VK_ERROR_DEVICE_LOST)
        _isLost = true;
    else
        errorOnce(std::string(operation) + " failed: " + toString(result));
}

void VKExecutor::execute(FramePacket& packet)
{
    // State blocks live in packets; a recycled packet can place a different one at the same address.
    _lastState = nullptr;
    replay(packet);
    if (_isLost)
        recover();
}

void VKExecutor::finishBeforeSuspend()
{
    if (!isUsable())
        return;
    endPass(PassEnd::FRAME);
    submit();
    check(_frames->waitIdle(), "waiting for the GPU");
    collect();
    trim(true); // Apps that hold little memory in the background are ended later.
    if (!_isLost)
        _pipelines->save();
}

void VKExecutor::setSurface(SurfaceHost* surface)
{
    if (surface != _surface)
        releaseWindow();
    RenderExecutor::setSurface(surface);
    if (_swapchain)
        _swapchain->setWindow(dynamic_cast<VKWindow*>(surface));
}

void VKExecutor::releaseWindow()
{
    if (!_frames)
        return;
    endPass(PassEnd::FRAME);
    submit();
    _frames->waitIdle();
    _swapchain->release();
    _isWindowPrepared = _isWindowDrawn = _isWindowDepthUsed = false;
}

// ------------------------------------------------------------------------------------------------ submissions

void VKExecutor::submit(VkSemaphore drawn)
{
    if (_waitsForWindow && _frames->isEmpty())
        _frames->draws(); // Without anything to draw, but the next frame needs the semaphore of the window again.
    if (_frames->isEmpty() && !drawn)
        return;
    finishUploads();
    check(_frames->submit(_waitsForWindow, drawn), "submitting work to the GPU");
    if (_frames->error() != VK_SUCCESS)
        _isLost = true; // Nothing says any more what was executed and what is signaled, so everything is created again.
    ++_submissionCount;
    _waitsForWindow = false;
    _stagedBytes = 0;
    // The submission still reads it, so the next one gets another.
    if (_uniforms.isValid())
        _retiredDrawing.add(_frames->serial() - 1, _uniforms);
    _uniforms = VKSlice();
    _uniformsUsed = 0;
    collect();
}

void VKExecutor::collect()
{
    const auto completed = _frames->completed();
    const auto& vk = _context->vk();
    const auto device = _context->device();
    _retiredDrawing.collect(completed, [this](const VKSlice& slice) { _drawingPool->free(slice); });
    _retiredStaging.collect(completed, [this](const VKSlice& slice) { _stagingPool->free(slice); });
    _pipelines->collect(completed);
    _descriptors->collect(completed);
    _retiredImages.collect(completed, [&](const RetiredImage& item) {
        for (const auto view : item.views)
            if (view)
                vk.DestroyImageView(device, view, nullptr);
        vk.DestroyImage(device, item.image, nullptr);
        _imagePool->free(item.memory);
    });
    _retiredShaders.collect(completed, [&](const std::array<VkShaderModule, 2>& modules) {
        for (const auto module : modules)
            vk.DestroyShaderModule(device, module, nullptr);
    });
}

/** Gives empty blocks of memory back, at once or after they were not needed for some time. */
void VKExecutor::trim(bool everything)
{
    _drawingPool->trim(everything);
    _stagingPool->trim(everything);
    _readbackPool->trim(everything);
    _imagePool->trim(everything);
}

// ---------------------------------------------------------------------------------------------------- buffers

bool VKExecutor::updateBuffer(Buffer& buffer, const UpdateBufferCommand& command)
{
    const bool isPart = !command.replaceAll;
    const uint32_t size = isPart ? buffer.size : command.size;
    if (isPart && buffer.copy.empty())
        buffer.copy.assign(buffer.slice.memory, buffer.slice.memory + buffer.size);
    if (!buffer.copy.empty())
    {
        buffer.copy.resize(size);
        std::memcpy(buffer.copy.data() + (isPart ? command.offset : 0), command.data, command.size);
    }

    // The GPU may still read what it has now. Then the new content goes to another place, and also if most would be unused.
    const bool fits = buffer.slice.size >= size && (buffer.slice.size <= 64 * 1024 || buffer.slice.size / 4 <= size);
    const bool canStay = buffer.slice.isValid() && fits && buffer.lastUsed <= _frames->completed();
    if (!canStay)
    {
        const auto slice = _drawingPool->allocate(size, 16);
        if (!slice.isValid())
        {
            errorOnce("out of video memory, a buffer keeps its old content");
            return false;
        }
        if (buffer.slice.isValid())
            _retiredDrawing.add(_frames->serial(), buffer.slice);
        buffer.slice = slice;
        buffer.lastUsed = 0;
    }
    if (isPart && canStay)
        std::memcpy(buffer.slice.memory + command.offset, command.data, command.size);
    else
        std::memcpy(buffer.slice.memory, isPart ? buffer.copy.data() : command.data, size);
    return true;
}

void VKExecutor::releaseBuffer(BufferHandle, Buffer& buffer)
{
    if (buffer.slice.isValid())
        _retiredDrawing.add(_frames->serial(), buffer.slice);
}

// --------------------------------------------------------------------------------------------------- textures

void VKExecutor::barrier(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspects, VkImageLayout before, VkImageLayout after, uint32_t firstLevel, uint32_t levels)
{
    struct Use
    {
        VkPipelineStageFlags stages;
        VkAccessFlags reads, writes;
    };
    const auto useOf = [this](VkImageLayout layout) -> Use {
        constexpr VkPipelineStageFlags TESTS = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        const VkPipelineStageFlags shaders = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | (_pipelines->readsTexturesInVertexShaders() ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT : 0);
        switch (layout)
        {
            // Passes leave textures in the resting layout, so it also stands for what was drawn.
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return {shaders | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: return {shaders | TESTS, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: return {TESTS, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
            case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return {VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT};
            case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR: return {VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0};
            default: return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, 0};
        }
    };
    auto source = useOf(before);
    const auto target = useOf(after);
    if (after == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
        source.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; // Also if nothing was drawn: this is the stage that waits until the window gave the image away.
    VkImageMemoryBarrier item{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    item.srcAccessMask = source.writes;
    item.dstAccessMask = target.reads | target.writes;
    item.oldLayout = before;
    item.newLayout = after;
    item.srcQueueFamilyIndex = item.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    item.image = image;
    item.subresourceRange = {aspects, firstLevel, levels, 0, VK_REMAINING_ARRAY_LAYERS};
    _context->vk().CmdPipelineBarrier(commands, source.stages, target.stages, 0, 0, nullptr, 0, nullptr, 1, &item);
}

VkCommandBuffer VKExecutor::beginTransfer(Texture& texture)
{
    const auto serial = _frames->serial();
    if (texture.usedInDraws == serial)
    {
        // Earlier draws have to see the old content.
        endOpenPass(PassEnd::TEXTURE_IS_NEEDED);
        const auto commands = _frames->draws();
        barrier(commands, texture.image, texture.aspects(), texture.restingLayout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        return commands;
    }
    const auto commands = _frames->uploads();
    if (texture.uploading == serial)
    {
        // The next copy may cover the same pixels as the last one.
        barrier(commands, texture.image, texture.aspects(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        return commands;
    }
    barrier(commands, texture.image, texture.aspects(), texture.isDefined ? texture.restingLayout() : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    texture.uploading = serial;
    _uploads.push_back({texture.image, texture.aspects(), texture.restingLayout()});
    return commands;
}

void VKExecutor::endTransfer(Texture& texture, VkCommandBuffer commands)
{
    texture.isDefined = true;
    if (texture.usedInDraws == _frames->serial())
        barrier(commands, texture.image, texture.aspects(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, texture.restingLayout());
    // Otherwise finishUploads() does it once for all changes.
}

void VKExecutor::finishUploads()
{
    if (_uploads.empty())
        return;
    const auto commands = _frames->uploads();
    for (const auto& upload : _uploads)
        barrier(commands, upload.image, upload.aspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, upload.after);
    _uploads.clear();
}

VkImageView VKExecutor::createView(VkImage image, const Texture& texture, bool forShaders)
{
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image = image;
    info.viewType = forShaders && texture.isCube() ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
    info.format = texture.pixels.format;
    info.components = forShaders ? texture.pixels.swizzle : VkComponentMapping{};
    const VkImageAspectFlags aspects = forShaders && texture.pixels.isDepth ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : texture.aspects();
    info.subresourceRange = {aspects, 0, forShaders ? texture.definedLevels : 1, 0, forShaders ? texture.faces() : 1};
    VkImageView view = VK_NULL_HANDLE;
    check(created(_context->vk().CreateImageView(_context->device(), &info, nullptr, &view), view), "creating a view of a texture");
    return view;
}

void VKExecutor::retireImage(Texture& texture)
{
    forgetImages();
    if (!texture.image)
        return;
    const auto serial = _frames->serial();
    for (const auto view : {texture.view, texture.target})
    {
        if (!view)
            continue;
        _descriptors->retireView(view, serial);
        _pipelines->retireView(view, serial);
    }
    _retiredImages.add(serial, {texture.image, texture.memory, {texture.view, texture.target}});
    texture.image = VK_NULL_HANDLE;
    texture.view = texture.target = VK_NULL_HANDLE;
    texture.memory = VKImageMemory();
    texture.isDefined = texture.isTarget = false;
    texture.levels = 1;
    texture.viewLevels = 0;
    texture.usedInDraws = texture.uploading = 0;
}

bool VKExecutor::ensureImage(Texture& texture, uint32_t levels, bool isTarget)
{
    if (texture.image && texture.levels >= levels && (texture.isTarget || !isTarget))
        return true;
    if (texture.pixels.format == VK_FORMAT_UNDEFINED)
        return false; // Reported when it was created.

    Texture old = texture;
    levels = std::max(levels, texture.image ? texture.levels : 1u);
    isTarget = isTarget || texture.isTarget || texture.usage == TextureUsage::RENDER_TARGET || texture.pixels.isDepth;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.flags = texture.isCube() ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = texture.pixels.format;
    info.extent = {texture.width, texture.height, 1};
    info.mipLevels = levels;
    info.arrayLayers = texture.faces();
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (isTarget)
        info.usage |= texture.pixels.isDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImage image = VK_NULL_HANDLE;
    VKImageMemory memory;
    const auto result = _context->vk().CreateImage(_context->device(), &info, nullptr, &image);
    if (result != VK_SUCCESS || !_imagePool->allocate(image, memory))
    {
        if (result == VK_SUCCESS)
            _context->vk().DestroyImage(_context->device(), image, nullptr);
        errorOnce("a texture of " + std::to_string(texture.width) + "x" + std::to_string(texture.height) + " could not be created: " + (result == VK_SUCCESS ? "out of video memory" : toString(result)));
        return false;
    }

    // It gets the content of the one it replaces.
    const bool wasDefined = old.image && old.isDefined, wasUsed = old.usedInDraws == _frames->serial(), wasUploading = old.uploading == _frames->serial();
    if (texture.image)
    {
        texture.image = VK_NULL_HANDLE;
        texture.view = texture.target = VK_NULL_HANDLE;
    }
    texture.image = image;
    texture.memory = memory;
    texture.levels = levels;
    texture.isTarget = isTarget;
    texture.isDefined = false;
    texture.viewLevels = 0;
    texture.usedInDraws = texture.uploading = 0;
    forgetImages();
    if (wasDefined)
    {
        if (wasUsed)
            endOpenPass(PassEnd::TEXTURE_IS_NEEDED);
        const auto commands = wasUsed ? _frames->draws() : _frames->uploads();
        const auto oldLayout = wasUploading && !wasUsed ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : old.restingLayout();
        barrier(commands, old.image, old.aspects(), oldLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(commands, image, texture.aspects(), VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        std::vector<VkImageCopy> copies;
        for (uint32_t level = 0; level < old.definedLevels; ++level)
        {
            VkImageCopy copy{};
            copy.srcSubresource = copy.dstSubresource = {texture.aspects(), level, 0, texture.faces()};
            copy.extent = {std::max(texture.width >> level, 1u), std::max(texture.height >> level, 1u), 1};
            copies.push_back(copy);
        }
        _context->vk().CmdCopyImage(commands, old.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(copies.size()), copies.data());
        if (wasUploading && !wasUsed)
            barrier(commands, old.image, old.aspects(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); // As finishUploads() expects it.
        if (wasUsed)
            texture.usedInDraws = _frames->serial();
        else
        {
            texture.uploading = _frames->serial();
            _uploads.push_back({image, texture.aspects(), texture.restingLayout()});
        }
        endTransfer(texture, commands);
    }
    if (old.image)
        retireImage(old);
    return true;
}

void VKExecutor::clearImage(Texture& texture, const VkClearColorValue& color)
{
    const auto commands = beginTransfer(texture);
    const VkImageSubresourceRange range{texture.aspects(), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (texture.pixels.isDepth)
    {
        const VkClearDepthStencilValue zero{};
        _context->vk().CmdClearDepthStencilImage(commands, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
    }
    else if (!texture.pixels.isCompressed())
    {
        _context->vk().CmdClearColorImage(commands, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
    }
    else
    {
        const auto bytes = texture.pixels.imageBytes(texture.width, texture.height);
        const auto slice = stage(bytes * texture.faces(), texture.pixels.bytesPerBlock);
        if (slice.isValid())
        {
            std::memset(slice.memory, 0, bytes * texture.faces());
            VkBufferImageCopy copy{};
            copy.bufferOffset = slice.offset;
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, texture.faces()};
            copy.imageExtent = {texture.width, texture.height, 1};
            _context->vk().CmdCopyBufferToImage(commands, slice.buffer, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        }
    }
    endTransfer(texture, commands);
}

bool VKExecutor::ensureContent(Texture& texture)
{
    if (!ensureImage(texture, 1, false))
        return false;
    if (!texture.isDefined)
        clearImage(texture, TRANSPARENT_BLACK);
    return true;
}

VKSlice VKExecutor::stage(uint32_t size, uint32_t alignment)
{
    const auto slice = _stagingPool->allocate(size, std::max(alignment, 16u));
    if (slice.isValid())
    {
        _retiredStaging.add(_frames->serial(), slice);
        _stagedBytes += size;
    }
    else
    {
        errorOnce("out of memory, a texture update is lost");
    }
    return slice;
}

void VKExecutor::defineTexture(TextureHandle, Texture& texture, const CommonTexture& previous, bool)
{
    const auto pixels = describePixelFormat(texture.format, *_context);
    if (pixels.format == VK_FORMAT_UNDEFINED)
        errorOnce("this device does not support the pixel format " + std::to_string(static_cast<int>(texture.format)));
    // Only the way it is sampled is new.
    const bool keepsImage = texture.image && previous.type == texture.type && previous.width == texture.width && previous.height == texture.height && texture.pixels.format == pixels.format
        && std::memcmp(&texture.pixels.swizzle, &pixels.swizzle, sizeof(pixels.swizzle)) == 0;
    if (!keepsImage)
    {
        retireImage(texture);
        texture.definedLevels = 1;
        texture.isRead = false;
    }
    texture.pixels = pixels;
    texture.vkSampler = VK_NULL_HANDLE;
}

void VKExecutor::uploadTexture(Texture& texture, const UploadTextureCommand& command)
{
    const auto& format = texture.pixels;
    if (format.format == VK_FORMAT_UNDEFINED || !ensureImage(texture, command.level ? rules::levelCount(texture.width, texture.height) : 1, false))
        return;
    if (command.level >= texture.definedLevels)
        texture.definedLevels = command.level + 1;

    const bool isWhole = command.width == rules::levelSize(texture.width, command.level) && command.height == rules::levelSize(texture.height, command.level) && texture.faces() == 1 && texture.levels == 1;
    if (!command.data)
    {
        // Without any size the game fills it later, piece by piece.
        if (isWhole || !texture.isDefined)
            clearImage(texture, TRANSPARENT_BLACK);
        return;
    }
    if (format.isDepth)
        return errorOnce("a texture for depth cannot be filled by the game");
    if (!isWhole && !texture.isDefined)
        clearImage(texture, TRANSPARENT_BLACK);

    const uint32_t bytes = format.imageBytes(command.width, command.height);
    const auto slice = stage(bytes, std::max<uint32_t>(format.bytesPerBlock, static_cast<uint32_t>(_context->properties().limits.optimalBufferCopyOffsetAlignment)));
    if (!slice.isValid())
        return;
    if (format.conversion == VKPixelFormat::Conversion::NONE)
        std::memcpy(slice.memory, command.data, bytes); // Then the image stores them as the game does.
    else
        convertPixels(format, static_cast<const uint8_t*>(command.data), slice.memory, command.width * command.height);
    const auto commands = beginTransfer(texture);
    VkBufferImageCopy copy{};
    copy.bufferOffset = slice.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, command.level, command.face, 1};
    copy.imageOffset = {static_cast<int32_t>(command.x), static_cast<int32_t>(command.y), 0};
    copy.imageExtent = {command.width, command.height, 1};
    _context->vk().CmdCopyBufferToImage(commands, slice.buffer, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    endTransfer(texture, commands);
    if (_stagedBytes > STAGED_BYTES_LIMIT)
    {
        endOpenPass(PassEnd::NEW_PASS);
        submit();
    }
}

void VKExecutor::generateMipmaps(Texture& texture)
{
    const uint32_t levels = rules::levelCount(texture.width, texture.height);
    if (!_context->supportsFormat(texture.pixels.format, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        return errorOnce("this device cannot generate mipmaps for the format " + std::to_string(static_cast<int>(texture.pixels.format)));
    if (levels == 1 || !ensureContent(texture) || !ensureImage(texture, levels, false))
        return;

    const auto& vk = _context->vk();
    const auto commands = beginTransfer(texture);
    for (uint32_t level = 1; level < levels; ++level)
    {
        barrier(commands, texture.image, texture.aspects(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, level - 1, 1);
        const auto sizeOf = [&texture](uint32_t level) { return VkOffset3D{static_cast<int32_t>(rules::levelSize(texture.width, level)), static_cast<int32_t>(rules::levelSize(texture.height, level)), 1}; };
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, texture.faces()};
        blit.srcOffsets[1] = sizeOf(level - 1);
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, texture.faces()};
        blit.dstOffsets[1] = sizeOf(level);
        vk.CmdBlitImage(commands, texture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    barrier(commands, texture.image, texture.aspects(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, levels - 1);
    texture.definedLevels = levels;
    endTransfer(texture, commands);
}

VkImageView VKExecutor::sampledView(Texture& texture)
{
    if (texture.view && texture.viewLevels == texture.definedLevels)
        return texture.view;
    if (texture.view)
    {
        _descriptors->retireView(texture.view, _frames->serial());
        _retiredImages.add(_frames->serial(), {VK_NULL_HANDLE, VKImageMemory(), {texture.view, VK_NULL_HANDLE}});
    }
    texture.view = createView(texture.image, texture, true);
    texture.viewLevels = texture.definedLevels;
    return texture.view;
}

bool VKExecutor::createAttachment(Attachment& attachment, VkFormat format, VkExtent2D extent, VkSampleCountFlagBits samples, VkImageUsageFlags usage)
{
    if (attachment.image && attachment.format == format && attachment.extent.width == extent.width && attachment.extent.height == extent.height)
        return true;
    retireAttachment(attachment);
    const auto& vk = _context->vk();
    const bool isDepth = (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {extent.width, extent.height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {isDepth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1};
    auto result = created(vk.CreateImage(_context->device(), &info, nullptr, &attachment.image), attachment.image);
    if (result == VK_SUCCESS && !_imagePool->allocate(attachment.image, attachment.memory))
        result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    view.image = attachment.image;
    if (result == VK_SUCCESS)
        result = created(vk.CreateImageView(_context->device(), &view, nullptr, &attachment.view), attachment.view);
    attachment.format = format;
    attachment.extent = extent;
    if (result == VK_SUCCESS)
        return true;
    retireAttachment(attachment);
    check(result, "creating an image as big as the window");
    return false;
}

void VKExecutor::retireAttachment(Attachment& attachment)
{
    if (attachment.view)
        _pipelines->retireView(attachment.view, _frames->serial());
    if (attachment.image)
        _retiredImages.add(_frames->serial(), {attachment.image, attachment.memory, {attachment.view, VK_NULL_HANDLE}});
    attachment = Attachment();
}

// --------------------------------------------------------------------------------------------------- programs

bool VKExecutor::createProgram(Program& program, const ProgramSource& source, ProgramReflection& reflection)
{
    // It describes itself the same way every time, so a reflection from before stays right.
    const auto packaged = _options.shaders.find(source);
    if (!packaged)
    {
        reflection.log = describeMissing(source);
        error(reflection.log);
        return false;
    }
    if (!reflection.linked)
        reflect(*packaged, reflection);

    const auto createModule = [this](const std::string& code) {
        std::vector<uint32_t> words(code.size() / 4);
        std::memcpy(words.data(), code.data(), words.size() * 4);
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = words.size() * 4;
        info.pCode = words.data();
        VkShaderModule module = VK_NULL_HANDLE;
        check(created(_context->vk().CreateShaderModule(_context->device(), &info, nullptr, &module), module), "creating a shader");
        return module;
    };
    program.stages.vertex = createModule(packaged->vertex);
    program.stages.fragment = createModule(packaged->fragment);

    VKTextureLayout textures;
    for (const auto& sampler : packaged->samplers)
    {
        if (!sampler.vertexName.empty() && !_pipelines->readsTexturesInVertexShaders())
        {
            // Pipelines and passes are made again, so nothing may use the ones that exist.
            endOpenPass(PassEnd::NEW_PASS);
            submit();
            _pipelines->setReadsTexturesInVertexShaders();
            _lastState = nullptr;
            // Only fragment shaders were able to see what is in textures until now.
            VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            visible.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            visible.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            _context->vk().CmdPipelineBarrier(_frames->uploads(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1, &visible, 0, nullptr, 0, nullptr);
        }
        program.addSampler(ShaderStage::VERTEX, static_cast<int32_t>(packaged->uniforms.size() + textures.size()), sampler.count, sampler.type == "samplerCube");
        textures.push_back(sampler.count);
    }
    program.layout = _descriptors->layout(textures);
    program.targetBytes = packaged->uniformBytes;
    program.dependsOnFlip = packaged->dependsOnFlip != 0;
    uint32_t sourceBytes = 0;
    for (const auto& uniform : packaged->uniforms)
    {
        const auto& type = describeType(uniform.type);
        sourceBytes += appendUniformCopies({type.columns, type.rows, uniform.count, uniform.isArray != 0}, sourceBytes, uniform.offset, program.uniforms);
    }
    for (const auto& attribute : packaged->attributes)
        for (uint32_t column = 0; column < describeType(attribute.type).columns; ++column)
            program.stages.locations.push_back(attribute.location + column);
    std::string problem;
    if (!program.stages.vertex || !program.stages.fragment || !program.layout)
        problem = " cannot be used on this device";
    else if (program.targetBytes > _descriptors->uniformRange())
        problem = " has " + std::to_string(program.targetBytes) + " bytes of uniforms, more than the supported " + std::to_string(_descriptors->uniformRange());
    if (!problem.empty())
    {
        error("the program " + packaged->name + problem);
        return false;
    }
    program.stages.layout = program.layout->pipeline;
    program.stages.id = ++_lastProgram;
    return true;
}

bool VKExecutor::inspectProgram(const ProgramSource& source, ProgramReflection& reflection)
{
    const auto packaged = _options.shaders.find(source);
    if (packaged)
        reflect(*packaged, reflection);
    else
        reflection.log = describeMissing(source);
    return true;
}

void VKExecutor::releaseProgram(ProgramHandle, Program& program)
{
    _pipelines->retireProgram(program.stages.id, _frames->serial());
    _retiredShaders.add(_frames->serial(), {program.stages.vertex, program.stages.fragment});
    _lastState = nullptr;
}

// ----------------------------------------------------------------------------------------------------- passes

void VKExecutor::clearInPass(const PassClear& clear)
{
    VkClearAttachment attachments[2]{};
    uint32_t count = 0;
    if (clear.color && _passFormat.color)
    {
        attachments[count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        std::memcpy(attachments[count].clearValue.color.float32, clear.colorValue, sizeof(clear.colorValue));
        if (!_writesAlpha)
            attachments[count].clearValue.color.float32[3] = 1.0f;
        ++count;
    }
    if ((clear.depth || clear.stencil) && _passFormat.depthStencil)
    {
        attachments[count].aspectMask = (clear.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (clear.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        attachments[count].clearValue.depthStencil = {clear.depthValue, clear.stencilValue};
        ++count;
    }
    if (!count)
        return;
    const VkClearRect area{{{0, 0}, _passExtent}, 0, 1};
    _context->vk().CmdClearAttachments(_frames->draws(), count, attachments, 1, &area);
}

bool VKExecutor::prepareWindow()
{
    if (_isWindowPrepared)
        return true;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    if (_swapchain->acquire())
    {
        extent = _swapchain->extent();
        format = _swapchain->format();
        _waitsForWindow = true;
    }
    else
    {
        extent = _windowDepth.image ? _windowDepth.extent : VkExtent2D{1, 1};
    }
    if (!drawsToShownImage())
    {
        // Nothing can be shown now, but a screenshot still has to be right.
        if (!createAttachment(_windowSubstitute, format, extent, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
            return false;
    }
    if (const auto problem = _swapchain->takeProblem(); !problem.empty())
        errorOnce(problem);
    if (drawsToShownImage())
        retireAttachment(_windowSubstitute);

    const auto window = dynamic_cast<VKWindow*>(_surface);
    const auto& limits = _context->properties().limits;
    const auto supported = limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts & limits.framebufferStencilSampleCounts;
    uint32_t samples = window ? std::bit_floor(static_cast<uint32_t>(std::max(window->sampleCount(), 1))) : 1;
    while (samples > 1 && !(supported & samples))
        samples /= 2;
    if (samples != static_cast<uint32_t>(_windowSamples))
    {
        retireAttachment(_windowDepth);
        retireAttachment(_windowSmooth);
        _windowSamples = static_cast<VkSampleCountFlagBits>(samples);
    }
    if (!createAttachment(_windowDepth, _context->depthStencilFormat(), extent, _windowSamples, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
        return false;
    if (samples > 1 && !createAttachment(_windowSmooth, format, extent, _windowSamples, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        return false;
    _isWindowPrepared = true;
    _isWindowDrawn = _isWindowDepthUsed = false;
    return true;
}

bool VKExecutor::beginPass(const PassTarget& target, Texture* color, Texture* depthStencil, const PassClear& clear)
{
    VKPassKey key{};
    key.colorLoad = clear.color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    key.depthLoad = clear.depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    key.stencilLoad = clear.stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    VKFramebufferKey framebuffer{};
    uint32_t viewCount = 0;
    _writesAlpha = true;

    if (target.isWindow)
    {
        if (!prepareWindow())
            return false;
        const bool isShown = drawsToShownImage();
        const bool isSmooth = _windowSamples != VK_SAMPLE_COUNT_1_BIT;
        const auto view = isShown ? _swapchain->view() : _windowSubstitute.view;
        key.format = {isShown ? _swapchain->format() : _windowSubstitute.format, _windowDepth.format, _windowSamples};
        // What an earlier frame left there means nothing.
        if (!_isWindowDrawn)
            key.colorLoad = VK_ATTACHMENT_LOAD_OP_CLEAR;
        if (!_isWindowDepthUsed)
            key.depthLoad = key.stencilLoad = VK_ATTACHMENT_LOAD_OP_CLEAR;
        key.colorBefore = _isWindowDrawn ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        key.colorAfter = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        key.depthStencilBefore = _isWindowDepthUsed ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        key.depthStencilAfter = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        _passExtent = _windowDepth.extent;
        VKPipelines::setView(framebuffer, viewCount++, isSmooth ? _windowSmooth.view : view);
        VKPipelines::setView(framebuffer, viewCount++, _windowDepth.view);
        if (isSmooth)
            VKPipelines::setView(framebuffer, viewCount++, view);
    }
    else
    {
        // A new image can end the drawing part, so both exist before the first one is used.
        for (const auto texture : {color, depthStencil})
            if (texture && !ensureImage(*texture, 1, true))
                return false;
        _passExtent = {UINT32_MAX, UINT32_MAX};
        for (const auto texture : {color, depthStencil})
        {
            if (!texture)
                continue;
            if (!texture->target)
                texture->target = createView(texture->image, *texture, false);
            if (!texture->target)
                return false;
            const auto before = texture->isDefined ? texture->restingLayout() : VK_IMAGE_LAYOUT_UNDEFINED;
            if (texture->pixels.isDepth)
            {
                key.format.depthStencil = texture->pixels.format;
                if (!texture->isDefined)
                    key.depthLoad = key.stencilLoad = VK_ATTACHMENT_LOAD_OP_CLEAR;
                const bool isReplaced = key.depthLoad == VK_ATTACHMENT_LOAD_OP_CLEAR && key.stencilLoad == VK_ATTACHMENT_LOAD_OP_CLEAR;
                key.depthStencilBefore = isReplaced ? VK_IMAGE_LAYOUT_UNDEFINED : before;
                key.depthStencilAfter = texture->restingLayout();
            }
            else
            {
                key.format.color = texture->pixels.format;
                if (!texture->isDefined)
                    key.colorLoad = VK_ATTACHMENT_LOAD_OP_CLEAR;
                key.colorBefore = key.colorLoad == VK_ATTACHMENT_LOAD_OP_CLEAR ? VK_IMAGE_LAYOUT_UNDEFINED : before;
                key.colorAfter = texture->restingLayout();
                _writesAlpha = texture->pixels.hasAlpha;
            }
            _passExtent.width = std::min(_passExtent.width, texture->width);
            _passExtent.height = std::min(_passExtent.height, texture->height);
            VKPipelines::setView(framebuffer, viewCount++, texture->target);
        }
        key.format.samples = VK_SAMPLE_COUNT_1_BIT;
    }

    // Without such an attachment these mean nothing, so passes that only differ in them are the same.
    if (key.format.color == VK_FORMAT_UNDEFINED)
    {
        key.colorLoad = VK_ATTACHMENT_LOAD_OP_LOAD;
        key.colorBefore = key.colorAfter = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    if (key.format.depthStencil == VK_FORMAT_UNDEFINED)
    {
        key.depthLoad = key.stencilLoad = VK_ATTACHMENT_LOAD_OP_LOAD;
        key.depthStencilBefore = key.depthStencilAfter = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    framebuffer.width = _passExtent.width;
    framebuffer.height = _passExtent.height;
    _passFormat = key.format;

    VkClearValue values[3]{};
    uint32_t next = 0;
    if (key.format.color)
    {
        values[next].color = target.isWindow ? OPAQUE_BLACK : TRANSPARENT_BLACK;
        if (clear.color)
            std::memcpy(values[next].color.float32, clear.colorValue, sizeof(clear.colorValue));
        if (!_writesAlpha)
            values[next].color.float32[3] = 1.0f;
        ++next;
    }
    if (key.format.depthStencil)
        values[next++].depthStencil = {clear.depth ? clear.depthValue : 1.0f, clear.stencil ? clear.stencilValue : 0};

    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = _pipelines->renderPass(key);
    info.framebuffer = _pipelines->framebuffer(framebuffer, key.format);
    info.renderArea.extent = _passExtent;
    info.clearValueCount = next;
    info.pClearValues = values;
    if (!info.renderPass || !info.framebuffer)
    {
        errorOnce("out of memory, a render pass is lost");
        return false;
    }
    _context->vk().CmdBeginRenderPass(_frames->draws(), &info, VK_SUBPASS_CONTENTS_INLINE);
    ++_renderPassCount;
    // Not earlier, because a pass that could not begin leaves the images as they were.
    if (target.isWindow)
        _isWindowDrawn = _isWindowDepthUsed = true;
    for (const auto texture : {color, depthStencil})
    {
        if (!texture)
            continue;
        texture->usedInDraws = _frames->serial();
        texture->isDefined = true;
    }
    _lastState = nullptr;
    return true;
}

void VKExecutor::finishPass(PassEnd)
{
    _context->vk().CmdEndRenderPass(_frames->draws());
}

// ------------------------------------------------------------------------------------------------------ draws

VKExecutor::Bound& VKExecutor::bound()
{
    if (_bound.submission != _frames->drawsId())
    {
        _bound = Bound();
        _bound.submission = _frames->drawsId();
        const VkDeviceSize offset = _attributeDefaults.offset;
        _context->vk().CmdBindVertexBuffers(_frames->draws(), VKPipelines::DEFAULTS_BINDING, 1, &_attributeDefaults.buffer, &offset);
    }
    return _bound;
}

bool VKExecutor::prepareTexture(Texture& texture)
{
    if (!ensureContent(texture))
        return false;
    const auto serial = _frames->serial();
    if (texture.pixels.isDepth && !texture.isRead)
    {
        // From now on it rests in a layout for shaders.
        const auto before = texture.restingLayout();
        texture.isRead = true;
        if (texture.usedInDraws == serial)
        {
            endOpenPass(PassEnd::TEXTURE_IS_NEEDED);
            barrier(_frames->draws(), texture.image, texture.aspects(), before, texture.restingLayout());
        }
        else if (texture.uploading == serial)
        {
            std::find_if(_uploads.begin(), _uploads.end(), [&texture](const Upload& item) { return item.image == texture.image; })->after = texture.restingLayout();
        }
        else
        {
            barrier(_frames->uploads(), texture.image, texture.aspects(), before, texture.restingLayout());
        }
    }
    if (!texture.vkSampler)
        texture.vkSampler = _descriptors->sampler(texture.sampler, texture.definedLevels > 1);
    texture.usedInDraws = serial;
    return sampledView(texture) && texture.vkSampler;
}

VKExecutor::Texture& VKExecutor::placeholder(bool isCube)
{
    auto& texture = _placeholders[isCube ? 1 : 0];
    prepareTexture(texture);
    return texture;
}

VkDescriptorSet VKExecutor::findTextures(const ResolvedDraw& draw)
{
    if (draw.hasSameImages)
        return _lastTextures;
    std::array<VKSampledImage, VKDescriptors::MAX_TEXTURES> images;
    for (std::size_t i = 0; i < draw.images.size(); ++i)
    {
        const auto& texture = *draw.images[i].texture;
        if (!texture.view || !texture.vkSampler)
            return _lastTextures = VK_NULL_HANDLE; // Not even the placeholder could be created, which was reported.
        images[i] = {texture.view, texture.vkSampler, texture.restingLayout()};
    }
    return _lastTextures = _descriptors->textures(*draw.program.layout, {images.data(), draw.images.size()}, _frames->serial());
}

bool VKExecutor::bindUniforms(Program& program, const DrawCommand& command)
{
    // Draws with the same values share one copy of them.
    const bool isWritten = program.writtenSet && program.writtenFrom == command.vertexUniforms && program.writtenPacket == packet().serial && program.writtenSubmission == _frames->serial();
    if (!isWritten)
    {
        const uint32_t alignment = std::max(static_cast<uint32_t>(_context->properties().limits.minUniformBufferOffsetAlignment), 16u);
        uint32_t offset = (_uniformsUsed + alignment - 1) & ~(alignment - 1);
        if (!_uniforms.isValid() || offset + _descriptors->uniformRange() > _uniforms.size)
        {
            if (_uniforms.isValid())
                _retiredDrawing.add(_frames->serial(), _uniforms);
            _uniforms = _drawingPool->allocate(UNIFORM_SLICE_SIZE, alignment);
            offset = 0;
            if (!_uniforms.isValid())
            {
                errorOnce("out of video memory for uniforms, draws are lost");
                return false;
            }
        }
        const auto source = static_cast<const uint8_t*>(command.vertexUniforms);
        for (const auto& copy : program.uniforms)
            std::memcpy(_uniforms.memory + offset + copy.target, source + copy.source, copy.size);
        _uniformsUsed = offset + program.targetBytes;
        program.writtenFrom = command.vertexUniforms;
        program.writtenPacket = packet().serial;
        program.writtenSubmission = _frames->serial();
        program.writtenOffset = _uniforms.offset + offset;
        program.writtenSet = _descriptors->uniforms(_uniforms.buffer, _frames->serial());
        if (!program.writtenSet)
            return false;
    }
    auto& bound = this->bound();
    if (bound.uniforms == program.writtenSet && bound.uniformOffset == program.writtenOffset && bound.layout == program.stages.layout)
        return true;
    _context->vk().CmdBindDescriptorSets(_frames->draws(), VK_PIPELINE_BIND_POINT_GRAPHICS, program.stages.layout, 0, 1, &program.writtenSet, 1, &program.writtenOffset);
    bound.uniforms = program.writtenSet;
    bound.uniformOffset = program.writtenOffset;
    return true;
}

VkPipeline VKExecutor::findPipeline(const ResolvedDraw& draw)
{
    const auto& command = draw.command;
    const auto& program = draw.program;
    const auto& state = *command.state;
    const uint32_t layoutId = command.layout ? command.layout->id : 0;
    const bool isSameState = _lastState == command.state && _lastStatePacket == packet().serial && _lastTarget == passes().targetId();
    if (isSameState && _lastKey.program == program.stages.id && _lastKey.layout == layoutId && _lastKey.primitive == command.primitive)
        return _lastPipeline;

    VKPipelineKey key{};
    key.program = program.stages.id;
    key.layout = layoutId;
    key.pass = _passFormat;
    key.primitive = command.primitive;
    if (state.cullMode != CullMode::NONE)
    {
        key.cull = state.cullMode == CullMode::BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_BIT;
        // The direction of the rows decides which way around the device sees a triangle.
        const bool isClockwise = (state.winding == Winding::CLOCK_WISE) == isUpsideDown();
        key.frontFace = isClockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    }
    key.writeMask = draw.writesColor() ? static_cast<uint32_t>(state.writeMask) & (_writesAlpha ? 0xFu : 0x7u) : 0;
    if (state.blendEnabled)
    {
        key.blends = 1;
        key.rgbOperation = state.rgbBlendOperation;
        key.alphaOperation = state.alphaBlendOperation;
        key.sourceRGB = state.sourceRGBBlendFactor;
        key.destinationRGB = state.destinationRGBBlendFactor;
        key.sourceAlpha = state.sourceAlphaBlendFactor;
        key.destinationAlpha = state.destinationAlphaBlendFactor;
    }
    if (draw.testsDepth())
    {
        key.testsDepth = 1;
        key.writesDepth = state.depthWriteEnabled != 0;
        key.depthCompare = state.depthCompare;
    }
    if (draw.testsStencil())
    {
        const auto side = [](const DrawState::Stencil& stencil) { return VKPipelineKey::Stencil{stencil.stencilFail, stencil.depthFail, stencil.pass, stencil.compare}; };
        key.testsStencil = 1;
        key.front = side(state.stencilFront);
        key.back = side(state.stencilBack);
    }
    _lastPipeline = _pipelines->pipeline(key, program.stages, command.layout);
    _lastKey = key;
    _lastState = command.state;
    _lastStatePacket = packet().serial;
    _lastTarget = passes().targetId();
    if (!_lastPipeline)
        errorOnce("the driver could not create a pipeline, draws are lost");
    return _lastPipeline;
}

void VKExecutor::applyState(const ResolvedDraw& draw)
{
    const auto& state = *draw.command.state;
    const auto& vk = _context->vk();
    const auto commands = _frames->draws();
    auto& bound = this->bound();
    const auto height = static_cast<float>(_passExtent.height);

    // OpenGL counts rows from the bottom. That is also the order of rows in textures, but the window starts at the top.
    VkViewport viewport{static_cast<float>(state.viewportX), static_cast<float>(state.viewportY), static_cast<float>(state.viewportWidth), static_cast<float>(state.viewportHeight), 0.0f, 1.0f};
    if (isUpsideDown())
    {
        viewport.y = height - viewport.y;
        viewport.height = -viewport.height;
    }
    if (std::memcmp(&viewport, &bound.viewport, sizeof(viewport)) != 0)
    {
        vk.CmdSetViewport(commands, 0, 1, &viewport);
        bound.viewport = viewport;
    }

    const auto area = rules::scissorArea(state, _passExtent.width, _passExtent.height);
    const uint32_t top = isUpsideDown() ? _passExtent.height - area.bottom - area.height : area.bottom;
    const VkRect2D scissor{{static_cast<int32_t>(area.left), static_cast<int32_t>(top)}, {area.width, area.height}};
    if (std::memcmp(&scissor, &bound.scissor, sizeof(scissor)) != 0)
    {
        vk.CmdSetScissor(commands, 0, 1, &scissor);
        bound.scissor = scissor;
    }

    // Also needed without a test, because pipelines leave it open.
    if (draw.testsStencil() || !bound.hasStencil)
    {
        const DrawState::Stencil* sides[] = {&state.stencilFront, &state.stencilBack};
        const VkStencilFaceFlags faces[] = {VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_FACE_BACK_BIT};
        for (int i = 0; i < 2; ++i)
        {
            auto& known = bound.stencil[i];
            const uint32_t wanted[3] = {sides[i]->reference & 0xFF, sides[i]->readMask & 0xFF, sides[i]->writeMask & 0xFF};
            if (!bound.hasStencil || known[0] != wanted[0])
                vk.CmdSetStencilReference(commands, faces[i], wanted[0]);
            if (!bound.hasStencil || known[1] != wanted[1])
                vk.CmdSetStencilCompareMask(commands, faces[i], wanted[1]);
            if (!bound.hasStencil || known[2] != wanted[2])
                vk.CmdSetStencilWriteMask(commands, faces[i], wanted[2]);
            std::copy(std::begin(wanted), std::end(wanted), known);
        }
        bound.hasStencil = true;
    }
}

void VKExecutor::draw(const ResolvedDraw& draw)
{
    const auto& command = draw.command;
    const auto& state = *command.state;
    const auto program = &draw.program;
    const auto vertexBuffer = &draw.vertexBuffer;
    const auto indexBuffer = draw.indexBuffer;
    const auto textures = program->textureCount ? findTextures(draw) : VK_NULL_HANDLE;
    if (program->textureCount && !textures)
        return;
    const auto pipeline = findPipeline(draw);
    if (!pipeline)
        return;

    const auto& vk = _context->vk();
    const auto commands = _frames->draws();
    auto& bound = this->bound();
    applyState(draw);
    if (bound.pipeline != pipeline)
    {
        vk.CmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        bound.pipeline = pipeline;
    }
    if (program->targetBytes && !bindUniforms(*program, command))
        return;
    if (textures && (bound.textures != textures || bound.layout != program->stages.layout))
    {
        vk.CmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, program->stages.layout, 1, 1, &textures, 0, nullptr);
        bound.textures = textures;
    }
    if (program->dependsOnFlip)
    {
        const float flip[2] = {isUpsideDown() ? -1.0f : 1.0f, isUpsideDown() ? static_cast<float>(_passExtent.height) : 0.0f};
        if (std::memcmp(flip, bound.flip, sizeof(flip)) != 0 || bound.layout != program->stages.layout)
            vk.CmdPushConstants(commands, program->stages.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(flip), flip);
        std::memcpy(bound.flip, flip, sizeof(flip));
    }
    bound.layout = program->stages.layout;

    if (command.primitive == PrimitiveType::LINE || command.primitive == PrimitiveType::LINE_STRIP)
    {
        const auto& range = _context->properties().limits.lineWidthRange;
        // OpenGL draws whole pixels and rounds the width for that, 2.5 to 2 and 3.5 to 4.
        const float width = _context->features().wideLines && state.lineWidth > 0.0f ? std::clamp(std::max(std::nearbyint(state.lineWidth), 1.0f), range[0], range[1]) : 1.0f;
        if (width < std::nearbyint(state.lineWidth))
            errorOnce("this device draws lines at most " + std::to_string(static_cast<int>(width)) + " pixels wide with Vulkan");
        // Pipelines without lines have a fixed width, which leaves this one undefined.
        vk.CmdSetLineWidth(commands, width);
    }
    if (bound.vertices != vertexBuffer->slice.buffer || bound.vertexOffset != vertexBuffer->slice.offset)
    {
        const VkDeviceSize offset = vertexBuffer->slice.offset;
        vk.CmdBindVertexBuffers(commands, 0, 1, &vertexBuffer->slice.buffer, &offset);
        bound.vertices = vertexBuffer->slice.buffer;
        bound.vertexOffset = vertexBuffer->slice.offset;
    }
    vertexBuffer->lastUsed = _frames->serial();
    if (!indexBuffer)
        return vk.CmdDraw(commands, draw.count, 1, command.start, 0);

    const uint32_t indexSize = rules::indexBytes(command.indexFormat);
    const auto indexType = indexSize == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    if (bound.indices != indexBuffer->slice.buffer || bound.indexOffset != indexBuffer->slice.offset || bound.indexType != indexType)
    {
        vk.CmdBindIndexBuffer(commands, indexBuffer->slice.buffer, indexBuffer->slice.offset, indexType);
        bound.indices = indexBuffer->slice.buffer;
        bound.indexOffset = indexBuffer->slice.offset;
        bound.indexType = indexType;
    }
    indexBuffer->lastUsed = _frames->serial();
    // Not split on purpose, even though Adreno GPUs are slow with a single draw call in one case. Their driver decides for every render
    // pass whether to draw tile by tile in the fast memory of the GPU or directly to the system memory, which Qualcomm calls FlexRender.
    // Its rules are not public, but few vertices or draw calls usually lead to the latter. That suits simple content, but probably not
    // large blended sprites that cover each other many times: 10000 of them took 24 ms with one draw call and 11 ms with three. More
    // draw calls for everything are no solution, because they keep the GPU busy for 10 to 30 % longer with simple content.
    vk.CmdDrawIndexed(commands, draw.count, 1, command.start / indexSize, 0, 0);
}

// ------------------------------------------------------------------------------- readback, native, present

bool VKExecutor::readImage(VkImage image, VkImageAspectFlags aspects, VkImageLayout layout, VkFormat format, const VkComponentMapping& swizzle, const VkRect2D& area, bool flips, ReadbackResult& result)
{
    const uint32_t bytes = bytesPerReadPixel(format);
    if (!bytes)
    {
        errorOnce("pixels of the format " + std::to_string(static_cast<int>(format)) + " cannot be read");
        return false;
    }
    const auto [width, height] = area.extent;
    const auto slice = _readbackPool->allocate(width * height * bytes, 16);
    const std::size_t rowBytes = std::size_t(width) * 4;
    auto pixels = allocatePixels(width, height);
    if (!slice.isValid() || !pixels)
    {
        _readbackPool->free(slice);
        errorOnce("out of memory, pixels cannot be read");
        return false;
    }

    const auto& vk = _context->vk();
    const auto commands = _frames->draws();
    barrier(commands, image, aspects, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.bufferOffset = slice.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {area.offset.x, area.offset.y, 0};
    copy.imageExtent = {width, height, 1};
    vk.CmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slice.buffer, 1, &copy);
    barrier(commands, image, aspects, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout);
    VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    visible.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    visible.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vk.CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &visible, 0, nullptr, 0, nullptr);
    submit();
    check(_frames->waitIdle(), "waiting for pixels");
    if (_isLost)
        return false; // The pool goes away as a whole.
    collect();

    _readbackPool->invalidate(slice);
    for (uint32_t row = 0; row < height; ++row)
        readPixels(format, swizzle, slice.memory + std::size_t(row) * width * bytes, pixels.get() + (flips ? height - 1 - row : row) * rowBytes, width);
    _readbackPool->free(slice);
    result.width = width;
    result.height = height;
    result.pixels = std::move(pixels);
    return true;
}

void VKExecutor::readTexture(Texture& texture, const ReadTextureCommand& command)
{
    if (!ensureContent(texture))
        return errorOnce("a texture of this format cannot be read");
    texture.usedInDraws = _frames->serial(); // An update that follows must not come before the copy.
    const VkRect2D area{{static_cast<int32_t>(command.x), static_cast<int32_t>(command.y)}, {command.width, command.height}};
    readImage(texture.image, texture.aspects(), texture.restingLayout(), texture.pixels.format, texture.pixels.swizzle, area, command.flip != 0, *command.result);
}

void VKExecutor::captureScreen(const CaptureScreenCommand& command)
{
    if (!_isWindowDrawn)
    {
        // Nothing was drawn yet, so it is black.
        if (!beginPass(PassTarget(), nullptr, nullptr, PassClear()))
            return;
        finishPass(PassEnd::READBACK);
    }
    const bool isShown = drawsToShownImage();
    if (isShown && !_swapchain->canBeRead())
        return errorOnce("this device cannot read the pixels of the window");
    // Rows of the window start at the top, which is what the caller wants. Its area starts at the bottom.
    const auto extent = _windowDepth.extent;
    const VkExtent2D size{std::min(command.width, extent.width), std::min(command.height, extent.height)};
    const bool isUpright = VKContext::testOptions().drawsUpright;
    const VkRect2D area{{0, isUpright ? 0 : static_cast<int32_t>(extent.height - size.height)}, size};
    readImage(isShown ? _swapchain->image() : _windowSubstitute.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, isShown ? _swapchain->format() : _windowSubstitute.format, {}, area, isUpright, *command.result);
}

void VKExecutor::present()
{
    if (!_frames && ++_framesWithoutDevice % RETRY_INTERVAL == 0)
        recover(); // It could not be set up again, which can change when memory is given back.
    if (!isUsable())
        return;
    if (_swapchain->isAcquired())
    {
        barrier(_frames->draws(), _swapchain->image(), VK_IMAGE_ASPECT_COLOR_BIT, drawsToShownImage() && _isWindowDrawn ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        submit(_swapchain->drawn());
        if (!_isLost)
            check(_swapchain->present(), "showing a frame");
    }
    else
    {
        submit();
    }
    _isWindowPrepared = _isWindowDrawn = _isWindowDepthUsed = false;
    trim(false);
}

VKExecutor::Statistics VKExecutor::statistics() const
{
    Statistics result;
    if (!_frames)
        return result;
    result.pipelines = _pipelines->statistics();
    result.images = _imagePool->statistics();
    result.drawing = _drawingPool->statistics();
    result.staging = _stagingPool->statistics();
    result.readback = _readbackPool->statistics();
    result.descriptorSets = _descriptors->setCount();
    result.submissions = _submissionCount;
    result.renderPasses = _renderPassCount;
    return result;
}

CC_BACKEND_END
