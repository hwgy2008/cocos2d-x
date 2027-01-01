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

#include "renderer/backend/executor/CommonExecutor.h"

#include <map>
#include <string>
#include <unordered_map>
#include <utility>

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

struct glslopt_ctx;

CC_BACKEND_BEGIN

class MetalWindow;

/** Owns one reference of an Objective-C object. The engine is compiled without ARC. */
template <typename T>
class Owned
{
public:
    Owned() = default;
    /** Takes over the reference that methods named new..., alloc or copy return. */
    explicit Owned(T object)
    : _object(object)
    {
    }
    Owned(Owned&& other) noexcept
    : _object(std::exchange(other._object, nil))
    {
    }
    Owned& operator=(Owned&& other) noexcept
    {
        if (this != &other)
        {
            [_object release];
            _object = std::exchange(other._object, nil);
        }
        return *this;
    }
    ~Owned() { [_object release]; }
    /** For objects returned by all other methods. */
    static Owned retain(T object) { return Owned([object retain]); }

    T get() const { return _object; }
    explicit operator bool() const { return _object != nil; }

private:
    T _object = nil;
};

struct MTLBufferResource : CommonBuffer
{
    Owned<id<MTLBuffer>> object;
    uint64_t lastUse = 0; ///< Serial of the last command buffer that refers to it.
};

struct MTLTextureResource : CommonTexture
{
    Owned<id<MTLTexture>> object;
    id<MTLSamplerState> samplerState = nil; ///< Belongs to the executor.
    bool hasLevels = false;      ///< The object has smaller levels.
    bool clearBeforeUse = false; ///< Filled with zeros by the first pass or before the first read.
    uint64_t lastUse = 0;        ///< Serial of the last frame whose commands refer to it.
    uint64_t lastUpload = 0;     ///< Serial of the last frame that wrote it before all of its commands.

    bool isRenderTarget() const { return usage == TextureUsage::RENDER_TARGET; }
    bool hasAttachmentStorage() const { return object && (object.get().usage & MTLTextureUsageRenderTarget); }
};

struct MTLProgramResource : CommonProgram
{
    id<MTLFunction> vertex = nil; ///< Belongs to the executor, like the next one.
    id<MTLFunction> fragment = nil;
    uint32_t attributes = 0;
};

struct MTLTypes
{
    using Buffer = MTLBufferResource;
    using Texture = MTLTextureResource;
    using Program = MTLProgramResource;
    struct Traits : CommonTraits
    {
        static constexpr bool CLEARS_INSIDE_PASSES = false;
    };
};

/**
 * Replays packets with Metal.
 *
 * All packets up to a present share one command buffer. The GPU works on it later, so a resource it may still read
 * is never written in place: a buffer gets new storage, a texture is written by a blit in the right place of the
 * command order. This keeps the result the same as executing every command at once.
 */
class MTLExecutor final : public CommonExecutor<MTLExecutor, MTLTypes>
{
public:
    MTLExecutor(ExecutorReports& reports, MetalWindow& window);
    ~MTLExecutor() override;

    const DeviceCaps& caps() const override { return _caps; }
    void execute(FramePacket& packet) override;
    void forgetState() override
    {
        _encoded = Encoded();
        forgetImages();
    }
    bool inspectProgram(const ProgramSource& source, ProgramReflection& reflection) override;
    void finishBeforeSuspend() override;

private:
    friend CommonExecutor;

    /** A translated and compiled shader, shared by all programs with the same source. */
    struct ShaderStageResource
    {
        Owned<id<MTLFunction>> function;
        std::vector<std::pair<std::string, UniformInfo>> uniforms;
        uint32_t uniformBytes = 0;
        std::vector<AttributeBindInfo> attributes;
        struct Sampler
        {
            int32_t location;
            uint32_t count;
            bool isCube;
        };
        std::vector<Sampler> samplers;
        std::string log;
    };

    struct PipelineKey
    {
        ProgramHandle program;
        uint32_t layout = 0;
        MTLPixelFormat color = MTLPixelFormatInvalid, depth = MTLPixelFormatInvalid, stencil = MTLPixelFormatInvalid;
        uint32_t blendEnabled = 0;
        ColorWriteMask writeMask = ColorWriteMask::NONE;
        BlendOperation rgbOperation{}, alphaOperation{};
        BlendFactor sourceRGB{}, destinationRGB{}, sourceAlpha{}, destinationAlpha{};
        bool operator==(const PipelineKey&) const = default;
    };
    struct PipelineKeyHash
    {
        std::size_t operator()(const PipelineKey& key) const;
    };

    struct DepthStencilKey
    {
        uint32_t values[13] = {};
        auto operator<=>(const DepthStencilKey&) const = default;
    };

    struct Pipeline
    {
        Owned<id<MTLRenderPipelineState>> state;
        bool usesDefaultAttribute = false;
    };

    /** What was set on the encoder, to leave out calls that change nothing. */
    struct Encoded
    {
        id<MTLRenderPipelineState> pipeline = nil;
        id<MTLDepthStencilState> depthStencil = nil;
        const DrawState* state = nullptr;
        uint32_t stateTarget = 0; ///< The target it was set for.
        id<MTLBuffer> vertexBuffer = nil;
        bool hasDefaultAttribute = false;
        id<MTLTexture> textures[2][MAX_TEXTURE_UNITS] = {};
        id<MTLSamplerState> samplers[2][MAX_TEXTURE_UNITS] = {};
    };

    struct FreeBuffer
    {
        Owned<id<MTLBuffer>> object;
        uint64_t lastUse = 0;
    };

    struct GpuProgress; ///< Shared with completion handlers, which may run after the executor is gone.

    // ---- what CommonExecutor asks for

    bool isUsable() const { return true; }
    uint64_t submission() const { return _serial; }
    void createBuffer(Buffer&, const CreateBufferCommand&) {} // Gets memory with its content.
    bool updateBuffer(Buffer& buffer, const UpdateBufferCommand& command);
    void releaseBuffer(BufferHandle, Buffer& buffer) { recycleBuffer(std::move(buffer.object), buffer.lastUse); }
    void defineTexture(TextureHandle handle, Texture& texture, const CommonTexture& previous, bool isNew);
    void uploadTexture(Texture& texture, const UploadTextureCommand& command);
    void applySampler(Texture& texture) { texture.samplerState = samplerFor(texture.sampler, texture.hasLevels); }
    void generateMipmaps(Texture& texture);
    void releaseTexture(TextureHandle, Texture&) {} // Command buffers retain what they use.
    bool createProgram(Program& program, const ProgramSource& source, ProgramReflection& reflection);
    void releaseProgram(ProgramHandle handle, Program& program);
    bool canBeTarget(const Texture& texture) const { return texture.object && (texture.isRenderTarget() || texture.format != PixelFormat::A8); }
    bool beginPass(const PassTarget& target, Texture* color, Texture* depthStencil, const PassClear& clear);
    void clearInPass(const PassClear&) {} // Never asked for, see MTLTypes.
    void finishPass(PassEnd reason);
    bool prepareTexture(Texture& texture);
    Texture& placeholder(bool isCube);
    void draw(const ResolvedDraw& draw);
    void readTexture(Texture& texture, const ReadTextureCommand& command);
    void captureScreen(const CaptureScreenCommand& command);
    void callNative(const NativeCall& call, std::span<Texture* const> textures, std::span<Buffer* const> buffers);
    void present();
    void setFrameBufferOnly(bool only);

    // ----

    void queryCaps();

    // ---- command buffers

    id<MTLCommandBuffer> commandBuffer();
    bool isInUse(uint64_t lastUse) const;
    /** Encodes copies: before everything of this frame if the resource was not used in it yet, otherwise in order. */
    id<MTLBlitCommandEncoder> blitEncoder(uint64_t lastUse);
    void endBlit();
    void commit();
    void commitAndWait();

    // ---- memory

    Owned<id<MTLBuffer>> acquireBuffer(NSUInteger length);
    void recycleBuffer(Owned<id<MTLBuffer>> buffer, uint64_t lastUse);
    /** Memory with a copy of the data that stays valid until this frame's commands have completed. */
    id<MTLBuffer> transientBuffer(const void* data, NSUInteger length, NSUInteger reverseRowBytes = 0);
    void trimBuffers();

    // ---- textures

    Owned<id<MTLTexture>> newTexture(const Texture& texture, bool mipmapped, bool target);
    bool expandTexture(Texture& texture, bool mipmapped, bool target);
    void markWritten(Texture& texture);
    void writeTexture(Texture& texture, const UploadTextureCommand& command, const void* data);
    void clearIfNeeded(Texture& texture);
    id<MTLSamplerState> samplerFor(const SamplerDescriptor& sampler, bool mipmapped);

    // ---- drawing

    bool acquireDrawable();
    ShaderStageResource& shaderFor(ShaderStage stage, const std::string& source);
    const Pipeline& pipelineFor(const ResolvedDraw& draw);
    id<MTLDepthStencilState> depthStencilFor(const ResolvedDraw& draw);
    /** False if nothing would be visible. */
    bool applyState(const ResolvedDraw& draw);
    void setUniforms(ShaderStage stage, const void* data, uint32_t size);
    void setTextures(const ResolvedDraw& draw);
    bool readPixels(id<MTLTexture> texture, const MTLRegion& region, bool flip, ReadbackResult& result);

    MetalWindow& _window;
    DeviceCaps _caps;

    Owned<id<MTLDevice>> _device;
    Owned<id<MTLCommandQueue>> _queue;
    std::shared_ptr<GpuProgress> _progress;
    uint64_t _serial = 1; ///< Of the command buffer being encoded.
    Owned<id<MTLCommandBuffer>> _commandBuffer;
    Owned<id<MTLCommandBuffer>> _uploadBuffer; ///< Committed before _commandBuffer.
    Owned<id<MTLCommandBuffer>> _lastCommitted;
    Owned<id<MTLBlitCommandEncoder>> _uploadBlit, _blit;
    NSUInteger _uploadBytes = 0;

    std::unordered_map<std::string, ShaderStageResource> _shaders[2]; ///< By source.
    std::unordered_map<PipelineKey, Pipeline, PipelineKeyHash> _pipelines;
    std::map<DepthStencilKey, Owned<id<MTLDepthStencilState>>> _depthStencilStates;
    std::unordered_map<uint32_t, Owned<id<MTLSamplerState>>> _samplers;
    std::multimap<NSUInteger, FreeBuffer> _freeBuffers; ///< By length.
    Texture _placeholders[2];                          ///< Black, the second one is a cube.
    glslopt_ctx* _translator = nullptr;

    Owned<id<CAMetalDrawable>> _drawable;
    bool _drawableIsNew = false;
    bool _drawableIsMissing = false; ///< Asking again in the same frame would wait up to a second each time.
    Owned<id<MTLTexture>> _windowDepthStencil;
    MTLPixelFormat _depthStencilFormat = MTLPixelFormatDepth32Float_Stencil8;

    Owned<id<MTLRenderCommandEncoder>> _encoder;
    MTLPixelFormat _colorFormat = MTLPixelFormatInvalid, _depthFormat = MTLPixelFormatInvalid, _stencilFormat = MTLPixelFormatInvalid;
    uint32_t _passWidth = 0, _passHeight = 0;
    Encoded _encoded;
};

CC_BACKEND_END
