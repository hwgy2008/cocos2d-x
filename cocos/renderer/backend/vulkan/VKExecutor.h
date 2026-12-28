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

#include "VKConversions.h"
#include "VKDescriptors.h"
#include "VKSwapchain.h"
#include "renderer/backend/executor/CommonExecutor.h"
#include "renderer/backend/shader/ShaderLibrary.h"

#include <array>

CC_BACKEND_BEGIN

/** Creates the executor for VKContext::active(). Call it on the main thread. nullptr if that fails, which is reported. */
std::unique_ptr<RenderExecutor> createVulkanExecutor(ExecutorReports& reports);

struct VKBufferResource : CommonBuffer
{
    VKSlice slice;
    uint64_t lastUsed = 0;     ///< The last submission that draws with it.
    std::vector<uint8_t> copy; ///< Of buffers that are updated in parts, because reading video memory is slow.
};

struct VKTextureResource : CommonTexture
{
    VKPixelFormat pixels;

    VkImage image = VK_NULL_HANDLE;
    VKImageMemory memory;
    uint32_t levels = 1;        ///< The image has.
    uint32_t definedLevels = 1; ///< The game has filled.
    bool isTarget = false;      ///< The image can be drawn to.
    bool isDefined = false;     ///< It has some content and is in its resting layout.
    bool isRead = false;        ///< Shaders have read it. Only matters for depth, which rests in another layout until then.
    uint64_t usedInDraws = 0;   ///< The last submission whose drawing part uses it.
    uint64_t uploading = 0;     ///< The last submission that changes it in its upload part.

    VkImageView view = VK_NULL_HANDLE; ///< For shaders.
    uint32_t viewLevels = 0;
    VkImageView target = VK_NULL_HANDLE; ///< For drawing to it.
    VkSampler vkSampler = VK_NULL_HANDLE;

    VkImageAspectFlags aspects() const { return pixels.isDepth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }
    VkImageLayout restingLayout() const
    {
        return !pixels.isDepth ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : isRead ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                                   : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
};

struct VKProgramResource : CommonProgram
{
    VKProgramStages stages;
    const VKDescriptors::Layout* layout = nullptr;
    std::vector<UniformCopy> uniforms;
    uint32_t targetBytes = 0;
    bool dependsOnFlip = false;

    // Where the values of the last draw were written to.
    const void* writtenFrom = nullptr;
    uint64_t writtenPacket = 0, writtenSubmission = 0;
    VkDescriptorSet writtenSet = VK_NULL_HANDLE;
    uint32_t writtenOffset = 0;
};

struct VKTypes
{
    using Buffer = VKBufferResource;
    using Texture = VKTextureResource;
    using Program = VKProgramResource;
    struct Traits : CommonTraits
    {
        static constexpr bool RUNS_NATIVE_CALLS = false; ///< They call OpenGL.
    };
};

/**
 * Executes packets with Vulkan. Two rules replace the tracking of every access:
 *
 * - Outside of render passes every texture is in its resting layout, in which shaders can read it. Whoever changes one puts
 *   it back. So draws never have to prepare a texture.
 * - A submission first executes uploads, then drawing. A texture is changed in the first part unless the second one has
 *   used it already; then the render pass ends and the change is recorded there. So every draw sees what it would see
 *   with OpenGL, and passes are rarely interrupted.
 *
 * Buffers need no synchronization, because memory the GPU may still read is never written: new content gets new memory.
 */
class VKExecutor final : public CommonExecutor<VKExecutor, VKTypes>
{
public:
    struct Options
    {
        ShaderLibrary shaders;
        std::string pipelineCachePath; ///< Empty to compile everything again after every start.
    };

    VKExecutor(ExecutorReports& reports, std::shared_ptr<VKContext> context, Options options);
    ~VKExecutor() override;

    const DeviceCaps& caps() const override { return _context->caps(); }
    void execute(FramePacket& packet) override;
    void setSurface(SurfaceHost* surface) override;
    void releaseWindow() override;
    void onContextLost() override;
    void checkDevice() override;
    bool inspectProgram(const ProgramSource& source, ProgramReflection& reflection) override;
    void finishBeforeSuspend() override;

    struct Statistics
    {
        VKPipelines::Statistics pipelines;
        VKMemoryStatistics images, drawing, staging, readback;
        std::size_t descriptorSets = 0;
        uint64_t submissions = 0, renderPasses = 0;
    };
    /** Call it while nothing is executed. */
    Statistics statistics() const;
    /** For tests: what happens when the driver loses the device. */
    void simulateDeviceLoss() { _isLost = true; }

private:
    friend CommonExecutor;

    /** An image that is not a texture of the game. */
    struct Attachment
    {
        VkImage image = VK_NULL_HANDLE;
        VKImageMemory memory;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{};
    };

    struct RetiredImage
    {
        VkImage image;
        VKImageMemory memory;
        VkImageView views[2];
    };

    /** What was recorded into the drawing part. */
    struct Bound
    {
        uint64_t submission = 0;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkDescriptorSet uniforms = VK_NULL_HANDLE, textures = VK_NULL_HANDLE;
        uint32_t uniformOffset = 0;
        VkBuffer vertices = VK_NULL_HANDLE, indices = VK_NULL_HANDLE;
        uint32_t vertexOffset = 0, indexOffset = 0;
        VkIndexType indexType = VK_INDEX_TYPE_UINT16;
        VkViewport viewport{};
        VkRect2D scissor{};
        uint32_t stencil[2][3] = {}; ///< Reference, read mask and write mask of front and back.
        bool hasStencil = false;
        float lineWidth = 0;
        float flip[2] = {};
    };

    // ---- what CommonExecutor asks for

    bool isUsable() const { return _frames && !_isLost; }
    uint64_t submission() const { return _frames->serial(); }
    void createBuffer(Buffer&, const CreateBufferCommand&) {} // Gets memory with its content.
    bool updateBuffer(Buffer& buffer, const UpdateBufferCommand& command);
    void releaseBuffer(BufferHandle handle, Buffer& buffer);
    void defineTexture(TextureHandle handle, Texture& texture, const CommonTexture& previous, bool isNew);
    void uploadTexture(Texture& texture, const UploadTextureCommand& command);
    void applySampler(Texture& texture) { texture.vkSampler = VK_NULL_HANDLE; }
    void generateMipmaps(Texture& texture);
    void releaseTexture(TextureHandle, Texture& texture) { retireImage(texture); }
    bool createProgram(Program& program, const ProgramSource& source, ProgramReflection& reflection);
    void releaseProgram(ProgramHandle handle, Program& program);
    bool canBeTarget(const Texture& texture) const { return texture.pixels.format != VK_FORMAT_UNDEFINED; }
    bool beginPass(const PassTarget& target, Texture* color, Texture* depthStencil, const PassClear& clear);
    void clearInPass(const PassClear& clear);
    void finishPass(PassEnd reason);
    /** Makes a texture ready for shaders. */
    bool prepareTexture(Texture& texture);
    Texture& placeholder(bool isCube);
    void draw(const ResolvedDraw& draw);
    void readTexture(Texture& texture, const ReadTextureCommand& command);
    void captureScreen(const CaptureScreenCommand& command);
    void present();
    void setFrameBufferOnly(bool) {}

    // ----

    bool createObjects();
    void destroyObjects();
    void recover();
    void check(VkResult result, const char* operation);

    // ---- images
    bool ensureImage(Texture& texture, uint32_t levels, bool isTarget);
    /** Gives it content if the game did not. */
    bool ensureContent(Texture& texture);
    void clearImage(Texture& texture, const VkClearColorValue& color);
    VkImageView sampledView(Texture& texture);
    VkImageView createView(VkImage image, const Texture& texture, bool forShaders);
    void retireImage(Texture& texture);
    /** Everything between these two finds the image in the layout for being copied to. */
    VkCommandBuffer beginTransfer(Texture& texture);
    void endTransfer(Texture& texture, VkCommandBuffer commands);
    void barrier(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspects, VkImageLayout before, VkImageLayout after, uint32_t firstLevel = 0, uint32_t levels = VK_REMAINING_MIP_LEVELS);
    void finishUploads();
    bool createAttachment(Attachment& attachment, VkFormat format, VkExtent2D extent, VkSampleCountFlagBits samples, VkImageUsageFlags usage);
    void retireAttachment(Attachment& attachment);
    VKSlice stage(uint32_t size, uint32_t alignment);
    bool readImage(VkImage image, VkImageAspectFlags aspects, VkImageLayout layout, VkFormat format, const VkComponentMapping& swizzle, const VkRect2D& area, bool flips, ReadbackResult& result);

    // ---- drawing
    bool prepareWindow();
    /** Whether the first row of the image is the highest one, as in the window. In textures it is the lowest one. */
    bool isUpsideDown() const { return passes().target().isWindow && !VKContext::testOptions().drawsUpright; }
    /** Whether the current frame is drawn to the image that will be shown. */
    bool drawsToShownImage() const { return _swapchain->isAcquired() && !VKContext::testOptions().drawsUpright; }
    Bound& bound();
    VkDescriptorSet findTextures(const ResolvedDraw& draw);
    bool bindUniforms(Program& program, const DrawCommand& command);
    VkPipeline findPipeline(const ResolvedDraw& draw);
    void applyState(const ResolvedDraw& draw);
    void submit(VkSemaphore drawn = VK_NULL_HANDLE);
    void collect();
    void trim(bool everything);

    std::shared_ptr<VKContext> _context;
    const Options _options;
    bool _isLost = false;
    uint32_t _framesWithoutDevice = 0;

    // Together they are everything that belongs to the device, in the order it is created.
    std::unique_ptr<VKFrames> _frames;
    std::unique_ptr<VKImagePool> _imagePool;
    std::unique_ptr<VKPipelines> _pipelines;
    std::unique_ptr<VKDescriptors> _descriptors;
    std::unique_ptr<VKBufferPool> _drawingPool, _stagingPool, _readbackPool;
    std::unique_ptr<VKSwapchain> _swapchain;

    uint32_t _lastProgram = 0;
    std::array<Texture, 2> _placeholders; ///< Black, for textures that are missing. The second one is a cube.
    VKSlice _attributeDefaults;

    VKRetired<RetiredImage> _retiredImages;
    VKRetired<VKSlice> _retiredDrawing, _retiredStaging;
    VKRetired<std::array<VkShaderModule, 2>> _retiredShaders;

    struct Upload
    {
        VkImage image;
        VkImageAspectFlags aspects;
        VkImageLayout after;
    };
    std::vector<Upload> _uploads; ///< Images the upload part of this submission changes.
    uint64_t _stagedBytes = 0;    ///< In this submission.
    VKSlice _uniforms;            ///< Where the uniforms of the next draws go.
    uint32_t _uniformsUsed = 0;

    VKPassFormat _passFormat;
    VkExtent2D _passExtent{};
    bool _writesAlpha = true;
    Bound _bound;

    // The draw before this one, to recognize one that differs in little.
    const DrawState* _lastState = nullptr;
    VKPipelineKey _lastKey{};
    VkPipeline _lastPipeline = VK_NULL_HANDLE;
    uint64_t _lastStatePacket = 0;
    uint32_t _lastTarget = 0; ///< The target it was for.
    VkDescriptorSet _lastTextures = VK_NULL_HANDLE;

    // The window during this frame.
    Attachment _windowDepth, _windowSmooth, _windowSubstitute; ///< The last one is drawn to while there is no window.
    VkSampleCountFlagBits _windowSamples = VK_SAMPLE_COUNT_1_BIT;
    bool _isWindowPrepared = false;
    bool _isWindowDrawn = false;     ///< Its color has content of this frame.
    bool _isWindowDepthUsed = false; ///< Same for depth and stencil.
    bool _waitsForWindow = false;    ///< The next submission is the first one that uses the image of the window.

    uint64_t _submissionCount = 0, _renderPassCount = 0;
};

CC_BACKEND_END
