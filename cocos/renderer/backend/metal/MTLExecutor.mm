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
#include "MTLExecutor.h"
#include "MetalWindow.h"
#include "NativeRenderContextMTL.h"
#include "platform/CCPlatformConfig.h"
#include "renderer/backend/DeviceInfo.h"
#include "renderer/backend/shader/ShaderPrecision.h"

#include "glsl_optimizer.h"

#include <algorithm>
#include <cstring>
#include <string_view>

CC_BACKEND_BEGIN

namespace {

constexpr NSUInteger MAX_FRAMES_ON_GPU = 3;
constexpr NSUInteger MAX_INLINE_UNIFORM_BYTES = 4096; ///< Limit of setVertexBytes and setFragmentBytes.
constexpr NSUInteger MAX_UPLOAD_BYTES = 32 * 1024 * 1024; ///< Uploads are handed to the GPU when more has gathered.
constexpr uint64_t FREE_BUFFER_LIFETIME = 120; ///< Frames until unused memory is given back.
constexpr NSUInteger VERTEX_BUFFER_INDEX = 0;
constexpr NSUInteger UNIFORM_BUFFER_INDEX = 1;
constexpr NSUInteger DEFAULT_ATTRIBUTE_INDEX = 2;

// ---- translation of enumerations

MTLVertexFormat toVertexFormat(VertexFormat format, bool normalized)
{
    switch (format)
    {
        case VertexFormat::FLOAT4:
            return MTLVertexFormatFloat4;
        case VertexFormat::FLOAT3:
            return MTLVertexFormatFloat3;
        case VertexFormat::FLOAT2:
            return MTLVertexFormatFloat2;
        case VertexFormat::FLOAT:
            return MTLVertexFormatFloat;
        case VertexFormat::INT4:
            return MTLVertexFormatInt4;
        case VertexFormat::INT3:
            return MTLVertexFormatInt3;
        case VertexFormat::INT2:
            return MTLVertexFormatInt2;
        case VertexFormat::INT:
            return MTLVertexFormatInt;
        case VertexFormat::USHORT4:
            return normalized ? MTLVertexFormatUShort4Normalized : MTLVertexFormatUShort4;
        case VertexFormat::USHORT2:
            return normalized ? MTLVertexFormatUShort2Normalized : MTLVertexFormatUShort2;
        case VertexFormat::UBYTE4:
            return normalized ? MTLVertexFormatUChar4Normalized : MTLVertexFormatUChar4;
    }
    return MTLVertexFormatInvalid;
}

MTLColorWriteMask toWriteMask(ColorWriteMask mask)
{
    const auto bits = static_cast<uint32_t>(mask);
    MTLColorWriteMask result = MTLColorWriteMaskNone;
    if (bits & static_cast<uint32_t>(ColorWriteMask::RED))
        result |= MTLColorWriteMaskRed;
    if (bits & static_cast<uint32_t>(ColorWriteMask::GREEN))
        result |= MTLColorWriteMaskGreen;
    if (bits & static_cast<uint32_t>(ColorWriteMask::BLUE))
        result |= MTLColorWriteMaskBlue;
    if (bits & static_cast<uint32_t>(ColorWriteMask::ALPHA))
        result |= MTLColorWriteMaskAlpha;
    return result;
}

MTLBlendFactor toBlendFactor(BlendFactor factor)
{
    switch (factor)
    {
        case BlendFactor::ZERO:
            return MTLBlendFactorZero;
        case BlendFactor::ONE:
            return MTLBlendFactorOne;
        case BlendFactor::SRC_COLOR:
            return MTLBlendFactorSourceColor;
        case BlendFactor::ONE_MINUS_SRC_COLOR:
            return MTLBlendFactorOneMinusSourceColor;
        case BlendFactor::SRC_ALPHA:
            return MTLBlendFactorSourceAlpha;
        case BlendFactor::ONE_MINUS_SRC_ALPHA:
            return MTLBlendFactorOneMinusSourceAlpha;
        case BlendFactor::DST_COLOR:
            return MTLBlendFactorDestinationColor;
        case BlendFactor::ONE_MINUS_DST_COLOR:
            return MTLBlendFactorOneMinusDestinationColor;
        case BlendFactor::DST_ALPHA:
            return MTLBlendFactorDestinationAlpha;
        case BlendFactor::ONE_MINUS_DST_ALPHA:
            return MTLBlendFactorOneMinusDestinationAlpha;
        case BlendFactor::SRC_ALPHA_SATURATE:
            return MTLBlendFactorSourceAlphaSaturated;
        case BlendFactor::BLEND_CLOLOR:
            return MTLBlendFactorBlendColor;
        default:
            return MTLBlendFactorZero;
    }
}

MTLBlendOperation toBlendOperation(BlendOperation operation)
{
    switch (operation)
    {
        case BlendOperation::SUBTRACT:
            return MTLBlendOperationSubtract;
        case BlendOperation::RESERVE_SUBTRACT:
            return MTLBlendOperationReverseSubtract;
        default:
            return MTLBlendOperationAdd;
    }
}

MTLCompareFunction toCompareFunction(CompareFunction function)
{
    switch (function)
    {
        case CompareFunction::NEVER:
            return MTLCompareFunctionNever;
        case CompareFunction::LESS:
            return MTLCompareFunctionLess;
        case CompareFunction::LESS_EQUAL:
            return MTLCompareFunctionLessEqual;
        case CompareFunction::GREATER:
            return MTLCompareFunctionGreater;
        case CompareFunction::GREATER_EQUAL:
            return MTLCompareFunctionGreaterEqual;
        case CompareFunction::EQUAL:
            return MTLCompareFunctionEqual;
        case CompareFunction::NOT_EQUAL:
            return MTLCompareFunctionNotEqual;
        case CompareFunction::ALWAYS:
            return MTLCompareFunctionAlways;
    }
    return MTLCompareFunctionAlways;
}

MTLStencilOperation toStencilOperation(StencilOperation operation)
{
    switch (operation)
    {
        case StencilOperation::KEEP:
            return MTLStencilOperationKeep;
        case StencilOperation::ZERO:
            return MTLStencilOperationZero;
        case StencilOperation::REPLACE:
            return MTLStencilOperationReplace;
        case StencilOperation::INVERT:
            return MTLStencilOperationInvert;
        case StencilOperation::INCREMENT_WRAP:
            return MTLStencilOperationIncrementWrap;
        case StencilOperation::DECREMENT_WRAP:
            return MTLStencilOperationDecrementWrap;
    }
    return MTLStencilOperationKeep;
}

MTLPrimitiveType toPrimitiveType(PrimitiveType type)
{
    switch (type)
    {
        case PrimitiveType::POINT:
            return MTLPrimitiveTypePoint;
        case PrimitiveType::LINE:
            return MTLPrimitiveTypeLine;
        case PrimitiveType::LINE_STRIP:
            return MTLPrimitiveTypeLineStrip;
        case PrimitiveType::TRIANGLE:
            return MTLPrimitiveTypeTriangle;
        case PrimitiveType::TRIANGLE_STRIP:
            return MTLPrimitiveTypeTriangleStrip;
    }
    return MTLPrimitiveTypeTriangle;
}

MTLCullMode toCullMode(CullMode mode)
{
    switch (mode)
    {
        case CullMode::NONE:
            return MTLCullModeNone;
        case CullMode::BACK:
            return MTLCullModeBack;
        case CullMode::FRONT:
            return MTLCullModeFront;
    }
    return MTLCullModeNone;
}

MTLSamplerAddressMode toAddressMode(SamplerAddressMode mode)
{
    switch (mode)
    {
        case SamplerAddressMode::REPEAT:
            return MTLSamplerAddressModeRepeat;
        case SamplerAddressMode::MIRROR_REPEAT:
            return MTLSamplerAddressModeMirrorRepeat;
        default:
            return MTLSamplerAddressModeClampToEdge;
    }
}

bool isLinear(SamplerFilter filter)
{
    return filter == SamplerFilter::LINEAR || filter == SamplerFilter::LINEAR_MIPMAP_LINEAR || filter == SamplerFilter::LINEAR_MIPMAP_NEAREST;
}

MTLSamplerMipFilter toMipFilter(SamplerFilter filter)
{
    switch (filter)
    {
        case SamplerFilter::NEAREST_MIPMAP_NEAREST:
        case SamplerFilter::LINEAR_MIPMAP_NEAREST:
            return MTLSamplerMipFilterNearest;
        case SamplerFilter::NEAREST_MIPMAP_LINEAR:
        case SamplerFilter::LINEAR_MIPMAP_LINEAR:
            return MTLSamplerMipFilterLinear;
        default:
            return MTLSamplerMipFilterNotMipmapped;
    }
}

MTLPixelFormat toPixelFormat(PixelFormat format, MTLPixelFormat depthStencilFormat)
{
    switch (format)
    {
        case PixelFormat::RGBA8888:
        case PixelFormat::RGB888: // expanded while uploading
            return MTLPixelFormatRGBA8Unorm;
        case PixelFormat::BGRA8888:
        case PixelFormat::DEFAULT:
            return MTLPixelFormatBGRA8Unorm;
        case PixelFormat::A8:
            return MTLPixelFormatA8Unorm;
        case PixelFormat::D24S8:
            return depthStencilFormat;
#if (CC_TARGET_PLATFORM == CC_PLATFORM_IOS)
        case PixelFormat::ETC2_RGB:
            return MTLPixelFormatETC2_RGB8;
        case PixelFormat::ETC2_RGBA:
            return MTLPixelFormatEAC_RGBA8;
        case PixelFormat::ASTC4x4:
            return MTLPixelFormatASTC_4x4_LDR;
        case PixelFormat::ASTC5x5:
            return MTLPixelFormatASTC_5x5_LDR;
        case PixelFormat::ASTC6x6:
            return MTLPixelFormatASTC_6x6_LDR;
        case PixelFormat::ASTC8x8:
            return MTLPixelFormatASTC_8x8_LDR;
        case PixelFormat::MTL_ABGR4:
            return MTLPixelFormatABGR4Unorm;
        case PixelFormat::MTL_BGR5A1:
            return MTLPixelFormatBGR5A1Unorm;
        case PixelFormat::MTL_B5G6R5:
            return MTLPixelFormatB5G6R5Unorm;
        case PixelFormat::PVRTC4A:
            return MTLPixelFormatPVRTC_RGBA_4BPP;
        case PixelFormat::PVRTC4:
            return MTLPixelFormatPVRTC_RGB_4BPP;
        case PixelFormat::PVRTC2A:
            return MTLPixelFormatPVRTC_RGBA_2BPP;
        case PixelFormat::PVRTC2:
            return MTLPixelFormatPVRTC_RGB_2BPP;
        case PixelFormat::ETC:
            return MTLPixelFormatETC2_RGB8;
#else
        case PixelFormat::S3TC_DXT1:
            return MTLPixelFormatBC1_RGBA;
        case PixelFormat::S3TC_DXT3:
            return MTLPixelFormatBC2_RGBA;
        case PixelFormat::S3TC_DXT5:
            return MTLPixelFormatBC3_RGBA;
#endif
        default:
            return MTLPixelFormatInvalid;
    }
}

bool isPVRTC(PixelFormat format)
{
    return format == PixelFormat::PVRTC4 || format == PixelFormat::PVRTC4A || format == PixelFormat::PVRTC2 || format == PixelFormat::PVRTC2A;
}

bool isDepthFormat(PixelFormat format)
{
    return format == PixelFormat::D24S8;
}

/** Whether the GPU can compute smaller levels of it. */
bool canGenerateMipmaps(PixelFormat format)
{
    switch (format)
    {
        case PixelFormat::RGBA8888:
        case PixelFormat::RGB888:
        case PixelFormat::BGRA8888:
        case PixelFormat::MTL_ABGR4:
        case PixelFormat::MTL_BGR5A1:
        case PixelFormat::MTL_B5G6R5:
            return true;
        default:
            return false;
    }
}

struct RowLayout
{
    NSUInteger rowBytes; ///< 0 for PVRTC, which has no rows.
    NSUInteger rows;
};

RowLayout rowLayout(PixelFormat format, uint32_t width, uint32_t height, uint32_t bitsPerElement)
{
    const NSUInteger blocksPerRow = (width + 3) / 4, blockRows = (height + 3) / 4;
    switch (format)
    {
        case PixelFormat::ETC:
        case PixelFormat::S3TC_DXT1:
            return {blocksPerRow * 8, blockRows};
        case PixelFormat::ETC2_RGB:
            return {blocksPerRow * 8, blockRows};
        case PixelFormat::S3TC_DXT3:
        case PixelFormat::S3TC_DXT5:
        case PixelFormat::ETC2_RGBA:
        case PixelFormat::ASTC4x4:
            return {blocksPerRow * 16, blockRows};
        case PixelFormat::ASTC5x5:
            return {NSUInteger(width + 4) / 5 * 16, NSUInteger(height + 4) / 5};
        case PixelFormat::ASTC6x6:
            return {NSUInteger(width + 5) / 6 * 16, NSUInteger(height + 5) / 6};
        case PixelFormat::ASTC8x8:
            return {NSUInteger(width + 7) / 8 * 16, NSUInteger(height + 7) / 8};
        case PixelFormat::RGB888:
            return {NSUInteger(width) * 4, height};
        default:
            if (isPVRTC(format))
                return {0, height};
            return {NSUInteger(width) * bitsPerElement / 8, height};
    }
}

template <typename T>
void combineHash(std::size_t& hash, T value)
{
    hash = (hash ^ static_cast<std::size_t>(value)) * 1099511628211ull;
}

} // namespace

struct MTLExecutor::GpuProgress
{
    std::atomic<uint64_t> completed{0};
    dispatch_semaphore_t freeFrames = dispatch_semaphore_create(MAX_FRAMES_ON_GPU);
    std::mutex mutex;
    std::string error;

    void recordError(id<MTLCommandBuffer> finished, uint64_t serial, const char* kind)
    {
        if (finished.status != MTLCommandBufferStatusError)
            return;
        const char* text = finished.error.localizedDescription.UTF8String;
        std::lock_guard<std::mutex> lock(mutex);
        if (error.empty())
            error = kind + std::to_string(serial) + ": " + (text ? text : "unknown reason");
    }

    // Completion handlers and synchronous readbacks can publish the same serial in either order.
    void complete(uint64_t serial)
    {
        auto previous = completed.load(std::memory_order_relaxed);
        while (previous < serial && !completed.compare_exchange_weak(previous, serial, std::memory_order_release, std::memory_order_relaxed))
        {
        }
    }

    ~GpuProgress() { dispatch_release(freeFrames); }
};

std::unique_ptr<RenderExecutor> createPlatformExecutor(ExecutorReports& reports)
{
    return std::make_unique<MTLExecutor>(reports, MetalWindow::getInstance());
}

std::size_t MTLExecutor::PipelineKeyHash::operator()(const PipelineKey& key) const
{
    std::size_t hash = 14695981039346656037ull;
    combineHash(hash, key.program.index);
    combineHash(hash, key.program.generation);
    combineHash(hash, key.layout);
    combineHash(hash, key.color);
    combineHash(hash, key.depth);
    combineHash(hash, key.stencil);
    combineHash(hash, key.blendEnabled);
    combineHash(hash, key.writeMask);
    combineHash(hash, key.rgbOperation);
    combineHash(hash, key.alphaOperation);
    combineHash(hash, key.sourceRGB);
    combineHash(hash, key.destinationRGB);
    combineHash(hash, key.sourceAlpha);
    combineHash(hash, key.destinationAlpha);
    return hash;
}

MTLExecutor::MTLExecutor(ExecutorReports& reports, MetalWindow& window)
: CommonExecutor(reports)
, _window(window)
, _device(Owned<id<MTLDevice>>::retain(window.getLayer().device))
, _queue([_device.get() newCommandQueue])
, _progress(std::make_shared<GpuProgress>())
{
    queryCaps();
}

MTLExecutor::~MTLExecutor()
{
    @autoreleasepool
    {
        finishBeforeSuspend();
    }
    if (_translator)
        glslopt_cleanup(_translator);
}

void MTLExecutor::queryCaps()
{
    id<MTLDevice> device = _device.get();
    _caps.vendor = "Apple";
    _caps.renderer = device.name.UTF8String;
    _caps.version = "Metal";
    _caps.maxVertexAttributes = 31;
    _caps.maxTextureUnits = MAX_TEXTURE_UNITS;
    _caps.maxSamples = 4;
    auto feature = [this](FeatureType type) -> bool& { return _caps.features[static_cast<uint32_t>(type)]; };
    feature(FeatureType::PACKED_DEPTH_STENCIL) = true;
    feature(FeatureType::DISCARD_FRAMEBUFFER) = true;
    feature(FeatureType::VAO) = true;
    feature(FeatureType::MAPBUFFER) = true;
    feature(FeatureType::IMG_FORMAT_BGRA8888) = true;
#if (CC_TARGET_PLATFORM == CC_PLATFORM_IOS)
    _caps.maxTextureSize = 8192;
    if (@available(iOS 13.0, tvOS 13.0, *))
    {
        if ([device supportsFamily:MTLGPUFamilyApple3])
            _caps.maxTextureSize = 16384;
    }
    feature(FeatureType::PVRTC) = true;
    feature(FeatureType::ETC1) = true;
    feature(FeatureType::ETC2) = true;
    if (@available(iOS 13.0, tvOS 13.0, *))
        feature(FeatureType::ASTC) = [device supportsFamily:MTLGPUFamilyApple2];
#if !TARGET_OS_TV
    else
        feature(FeatureType::ASTC) = [device supportsFeatureSet:MTLFeatureSet_iOS_GPUFamily2_v1];
#endif
#else
    _caps.maxTextureSize = 16384;
    feature(FeatureType::S3TC) = true;
    if (device.isDepth24Stencil8PixelFormatSupported)
    {
        feature(FeatureType::DEPTH24) = true;
        _depthStencilFormat = MTLPixelFormatDepth24Unorm_Stencil8;
    }
#endif
}

void MTLExecutor::execute(FramePacket& packet)
{
    @autoreleasepool
    {
        _encoded.state = nullptr; // a recycled packet can place a different state at the same address
        replay(packet);

        std::string problem;
        {
            std::lock_guard<std::mutex> lock(_progress->mutex);
            problem.swap(_progress->error);
        }
        if (!problem.empty())
            error("the GPU could not finish a frame: " + problem);
    }
}

// ---- command buffers -------------------------------------------------------------------------------

bool MTLExecutor::isInUse(uint64_t lastUse) const
{
    return lastUse > _progress->completed.load(std::memory_order_acquire);
}

id<MTLCommandBuffer> MTLExecutor::commandBuffer()
{
    if (!_commandBuffer)
    {
        dispatch_semaphore_wait(_progress->freeFrames, DISPATCH_TIME_FOREVER);
        _commandBuffer = Owned<id<MTLCommandBuffer>>::retain([_queue.get() commandBuffer]);
    }
    return _commandBuffer.get();
}

id<MTLBlitCommandEncoder> MTLExecutor::blitEncoder(uint64_t lastUse)
{
    if (lastUse != _serial)
    {
        // Nothing of this frame depends on the old content, so the pass that is being encoded need not be split.
        if (!_uploadBlit)
        {
            if (!_uploadBuffer)
                _uploadBuffer = Owned<id<MTLCommandBuffer>>::retain([_queue.get() commandBuffer]);
            _uploadBlit = Owned<id<MTLBlitCommandEncoder>>::retain([_uploadBuffer.get() blitCommandEncoder]);
        }
        return _uploadBlit.get();
    }
    endOpenPass(PassEnd::TEXTURE_IS_NEEDED);
    if (!_blit)
        _blit = Owned<id<MTLBlitCommandEncoder>>::retain([commandBuffer() blitCommandEncoder]);
    return _blit.get();
}

void MTLExecutor::endBlit()
{
    if (_blit)
    {
        [_blit.get() endEncoding];
        _blit = {};
    }
}

void MTLExecutor::commit()
{
    endOpenPass(PassEnd::NEW_PASS);
    endBlit();
    if (_uploadBlit)
    {
        [_uploadBlit.get() endEncoding];
        _uploadBlit = {};
    }
    if (!_commandBuffer && !_uploadBuffer)
        return;

    id<MTLCommandBuffer> frame = commandBuffer(); // also when there are only uploads: its completion tells they are done
    auto progress = _progress;
    const auto serial = _serial;
    if (_uploadBuffer)
    {
        // Uploads can fail independently. Only the frame releases the shared submission's resources.
        [_uploadBuffer.get() addCompletedHandler:^(id<MTLCommandBuffer> finished) {
          progress->recordError(finished, serial, "upload buffer ");
        }];
        [_uploadBuffer.get() commit];
        _uploadBuffer = {};
    }
    _uploadBytes = 0;

    [frame addCompletedHandler:^(id<MTLCommandBuffer> finished) {
      progress->recordError(finished, serial, "command buffer ");
      progress->complete(serial);
      dispatch_semaphore_signal(progress->freeFrames);
    }];
    [frame commit];
    _lastCommitted = std::move(_commandBuffer);
    ++_serial;
}

void MTLExecutor::commitAndWait()
{
    commit();
    if (!_lastCommitted)
        return;
    [_lastCommitted.get() waitUntilCompleted];
    // The handler that records this runs on another thread and may be later than the return from waiting.
    _progress->complete(_serial - 1);
}

void MTLExecutor::finishBeforeSuspend()
{
    // iOS ends apps whose commands reach the GPU while they are in the background.
    endPass(PassEnd::NEW_PASS);
    commitAndWait();
    _drawable = {};
}

// ---- memory ----------------------------------------------------------------------------------------

Owned<id<MTLBuffer>> MTLExecutor::acquireBuffer(NSUInteger length)
{
    const NSUInteger granularity = length > 65536 ? 65536 : 256;
    length = std::max<NSUInteger>((length + granularity - 1) / granularity * granularity, granularity);
    for (auto it = _freeBuffers.lower_bound(length); it != _freeBuffers.end() && it->first <= length * 2; ++it)
    {
        if (isInUse(it->second.lastUse))
            continue;
        auto buffer = std::move(it->second.object);
        _freeBuffers.erase(it);
        return buffer;
    }
    return Owned<id<MTLBuffer>>([_device.get() newBufferWithLength:length options:MTLResourceStorageModeShared]);
}

void MTLExecutor::recycleBuffer(Owned<id<MTLBuffer>> buffer, uint64_t lastUse)
{
    if (!buffer)
        return;
    const NSUInteger length = buffer.get().length;
    _freeBuffers.emplace(length, FreeBuffer{std::move(buffer), lastUse});
}

id<MTLBuffer> MTLExecutor::transientBuffer(const void* data, NSUInteger length, NSUInteger reverseRowBytes)
{
    auto buffer = acquireBuffer(length);
    id<MTLBuffer> object = buffer.get();
    if (!object)
    {
        error("out of memory for " + std::to_string(length) + " bytes of frame data");
        return nil;
    }
    if (!data)
        std::memset(object.contents, 0, length);
    else if (reverseRowBytes && reverseRowBytes < length)
    {
        const auto source = static_cast<const uint8_t*>(data);
        auto destination = static_cast<uint8_t*>(object.contents);
        for (NSUInteger offset = 0; offset < length; offset += reverseRowBytes)
            std::memcpy(destination + offset, source + length - offset - reverseRowBytes, reverseRowBytes);
    }
    else
        std::memcpy(object.contents, data, length);
    recycleBuffer(std::move(buffer), _serial);
    return object;
}

void MTLExecutor::trimBuffers()
{
    for (auto it = _freeBuffers.begin(); it != _freeBuffers.end();)
    {
        if (it->second.lastUse + FREE_BUFFER_LIFETIME < _serial)
            it = _freeBuffers.erase(it);
        else
            ++it;
    }
}

bool MTLExecutor::updateBuffer(Buffer& buffer, const UpdateBufferCommand& command)
{
    const uint32_t size = command.replaceAll ? command.size : buffer.size;
    if (!buffer.object || buffer.object.get().length < size || isInUse(buffer.lastUse))
    {
        auto storage = acquireBuffer(size);
        if (!storage)
        {
            errorOnce("out of memory, a buffer keeps its old content");
            return false;
        }
        if (!command.replaceAll && buffer.object)
            std::memcpy(storage.get().contents, buffer.object.get().contents, buffer.size);
        recycleBuffer(std::move(buffer.object), buffer.lastUse);
        buffer.object = std::move(storage);
        buffer.lastUse = 0;
    }
    if (command.size)
        std::memcpy(static_cast<uint8_t*>(buffer.object.get().contents) + command.offset, command.data, command.size);
    return true;
}

// ---- textures --------------------------------------------------------------------------------------

Owned<id<MTLTexture>> MTLExecutor::newTexture(const Texture& texture, bool mipmapped, bool target)
{
    const auto format = toPixelFormat(texture.format, _depthStencilFormat);
    if (format == MTLPixelFormatInvalid || !texture.width || !texture.height)
        return {};
    MTLTextureDescriptor* descriptor = texture.isCube()
                                           ? [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:format size:texture.width mipmapped:mipmapped]
                                           : [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:texture.width height:texture.height mipmapped:mipmapped];
    descriptor.usage = MTLTextureUsageShaderRead;
    if (target)
    {
        descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        descriptor.storageMode = MTLStorageModePrivate;
    }
    return Owned<id<MTLTexture>>([_device.get() newTextureWithDescriptor:descriptor]);
}

id<MTLSamplerState> MTLExecutor::samplerFor(const SamplerDescriptor& sampler, bool mipmapped)
{
    const uint32_t key = static_cast<uint32_t>(sampler.magFilter) | static_cast<uint32_t>(sampler.minFilter) << 6 | static_cast<uint32_t>(sampler.sAddressMode) << 12 | static_cast<uint32_t>(sampler.tAddressMode) << 18 | uint32_t(mipmapped) << 24;
    auto& state = _samplers[key];
    if (!state)
    {
        MTLSamplerDescriptor* descriptor = [[[MTLSamplerDescriptor alloc] init] autorelease];
        descriptor.magFilter = isLinear(sampler.magFilter) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        descriptor.minFilter = isLinear(sampler.minFilter) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        descriptor.mipFilter = mipmapped ? toMipFilter(sampler.minFilter) : MTLSamplerMipFilterNotMipmapped;
        descriptor.sAddressMode = toAddressMode(sampler.sAddressMode);
        descriptor.tAddressMode = toAddressMode(sampler.tAddressMode);
        state = Owned<id<MTLSamplerState>>([_device.get() newSamplerStateWithDescriptor:descriptor]);
    }
    return state.get();
}

void MTLExecutor::defineTexture(TextureHandle, Texture& texture, const CommonTexture&, bool)
{
    // Always a new object. Commands that use a previous definition keep it alive.
    texture.isFilled = false;
    texture.hasLevels = texture.clearBeforeUse = false;
    texture.lastUse = texture.lastUpload = 0;
    texture.samplerState = samplerFor(texture.sampler, false);
    texture.object = newTexture(texture, false, texture.isRenderTarget() || isDepthFormat(texture.format));
    if (!texture.object && texture.width && texture.height)
        errorOnce("a texture of " + std::to_string(texture.width) + "x" + std::to_string(texture.height) + " with format " + std::to_string(static_cast<int>(texture.format)) + " could not be created");
}

bool MTLExecutor::expandTexture(Texture& texture, bool mipmapped, bool target)
{
    // Both usage and level count are immutable in Metal. Pay for the extra storage only on first use.
    auto complete = newTexture(texture, mipmapped, target);
    if (!complete)
    {
        errorOnce("cannot allocate the additional texture storage");
        return false;
    }
    if (texture.object && texture.isFilled && !texture.clearBeforeUse)
    {
        id<MTLBlitCommandEncoder> blit = blitEncoder(texture.lastUse);
        const auto levels = texture.object.get().mipmapLevelCount;
        for (NSUInteger slice = 0; slice < texture.faces(); ++slice)
        {
            for (NSUInteger level = 0; level < levels; ++level)
            {
                [blit copyFromTexture:texture.object.get()
                          sourceSlice:slice
                          sourceLevel:level
                         sourceOrigin:MTLOriginMake(0, 0, 0)
                           sourceSize:MTLSizeMake(std::max(1u, texture.width >> level), std::max(1u, texture.height >> level), 1)
                            toTexture:complete.get()
                     destinationSlice:slice
                     destinationLevel:level
                    destinationOrigin:MTLOriginMake(0, 0, 0)];
            }
        }
        markWritten(texture);
    }
    texture.object = std::move(complete);
    texture.hasLevels = mipmapped;
    texture.samplerState = samplerFor(texture.sampler, mipmapped);
    return true;
}

void MTLExecutor::markWritten(Texture& texture)
{
    texture.lastUpload = _serial;
}

void MTLExecutor::writeTexture(Texture& texture, const UploadTextureCommand& command, const void* data)
{
    const auto layout = rowLayout(texture.format, command.width, command.height, texture.bitsPerElement);
    // Render targets use window coordinates. Image textures keep the original row order of the file.
    const bool target = texture.hasAttachmentStorage();
    const auto y = target ? rules::levelSize(texture.height, command.level) - command.y - command.height : command.y;
    const auto region = MTLRegionMake2D(command.x, y, command.width, command.height);
    const NSUInteger imageBytes = layout.rowBytes ? layout.rowBytes * layout.rows : command.size;
    id<MTLTexture> object = texture.object.get();

    // Once a blit writes a texture, a separate CPU copy may be stale even after the GPU finishes.
    // Keep subsequent writes on the GPU unless both processors share the same storage.
    const auto storage = object.storageMode;
    if (storage != MTLStorageModePrivate && (!texture.lastUpload || storage == MTLStorageModeShared)
        && !isInUse(std::max(texture.lastUse, texture.lastUpload)))
    {
        // The GPU does not read it, so the CPU can write it directly.
        std::vector<uint8_t> zeros;
        if (!data)
        {
            zeros.resize(imageBytes);
            data = zeros.data();
        }
        [object replaceRegion:region mipmapLevel:command.level slice:command.face withBytes:data bytesPerRow:layout.rowBytes bytesPerImage:layout.rowBytes ? imageBytes : 0];
        return;
    }

    id<MTLBuffer> staging = transientBuffer(data, imageBytes, target ? layout.rowBytes : 0);
    if (!staging)
        return;
    MTLBlitOption options = MTLBlitOptionNone;
#if (CC_TARGET_PLATFORM == CC_PLATFORM_IOS)
    if (isPVRTC(texture.format))
        options = MTLBlitOptionRowLinearPVRTC;
#endif
    [blitEncoder(texture.lastUse) copyFromBuffer:staging
                                    sourceOffset:0
                               sourceBytesPerRow:layout.rowBytes
                             sourceBytesPerImage:layout.rowBytes ? imageBytes : 0
                                      sourceSize:region.size
                                       toTexture:object
                                destinationSlice:command.face
                                destinationLevel:command.level
                               destinationOrigin:region.origin
                                         options:options];
    markWritten(texture);
    _uploadBytes += imageBytes;
}

void MTLExecutor::uploadTexture(Texture& texture, const UploadTextureCommand& command)
{
    // Without any size all of the content follows. There is nothing to do, the texture has its memory already.
    if (!texture.object || (!command.data && !command.size))
        return;
    if (command.data && isDepthFormat(texture.format))
        return errorOnce("a texture for depth cannot be filled by the game");
    if (!command.data && texture.hasAttachmentStorage())
    {
        texture.clearBeforeUse = true;
        return;
    }

    if (command.level > 0 && !texture.hasLevels && !expandTexture(texture, true, texture.hasAttachmentStorage()))
        return;
    const void* data = command.data;
    std::vector<uint8_t> expanded;
    if (data && texture.format == PixelFormat::RGB888)
    {
        const std::size_t pixels = std::size_t(command.width) * command.height;
        const auto source = static_cast<const uint8_t*>(data);
        expanded.resize(pixels * 4);
        for (std::size_t i = 0; i < pixels; ++i)
        {
            expanded[i * 4] = source[i * 3];
            expanded[i * 4 + 1] = source[i * 3 + 1];
            expanded[i * 4 + 2] = source[i * 3 + 2];
            expanded[i * 4 + 3] = 255;
        }
        data = expanded.data();
    }
    if (!command.wholeLevel)
        clearIfNeeded(texture); // the part that is not written must be defined
    texture.clearBeforeUse = false;
    writeTexture(texture, command, data);

    if (_uploadBytes > MAX_UPLOAD_BYTES && !_commandBuffer)
        commit(); // a long loading phase without frames
}

void MTLExecutor::generateMipmaps(Texture& texture)
{
    if (!texture.object || !canGenerateMipmaps(texture.format) || (texture.width == 1 && texture.height == 1))
        return;
    if (!texture.hasLevels && !expandTexture(texture, true, texture.hasAttachmentStorage()))
        return;
    [blitEncoder(texture.lastUse) generateMipmapsForTexture:texture.object.get()];
    markWritten(texture);
}

void MTLExecutor::clearIfNeeded(Texture& texture)
{
    if (!texture.clearBeforeUse)
        return;
    texture.clearBeforeUse = false;
    endOpenPass(PassEnd::TEXTURE_IS_NEEDED);
    endBlit();
    MTLRenderPassDescriptor* descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
    if (isDepthFormat(texture.format))
    {
        descriptor.depthAttachment.texture = texture.object.get();
        descriptor.depthAttachment.loadAction = MTLLoadActionClear;
        descriptor.depthAttachment.storeAction = MTLStoreActionStore;
        descriptor.depthAttachment.clearDepth = 0;
        descriptor.stencilAttachment.texture = texture.object.get();
        descriptor.stencilAttachment.loadAction = MTLLoadActionClear;
        descriptor.stencilAttachment.storeAction = MTLStoreActionStore;
        descriptor.stencilAttachment.clearStencil = 0;
    }
    else
    {
        descriptor.colorAttachments[0].texture = texture.object.get();
        descriptor.colorAttachments[0].loadAction = MTLLoadActionClear;
        descriptor.colorAttachments[0].storeAction = MTLStoreActionStore;
        descriptor.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    }
    [[commandBuffer() renderCommandEncoderWithDescriptor:descriptor] endEncoding];
    texture.lastUse = _serial;
}

// ---- programs --------------------------------------------------------------------------------------

namespace {

// Match Metal types, including constructors, without changing identifiers containing "half".
size_t findHalfType(std::string_view code, size_t start)
{
    constexpr std::string_view identifiers = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    for (auto pos = code.find("half", start); pos != code.npos; pos = code.find("half", pos + 4))
    {
        if (pos && identifiers.find(code[pos - 1]) != identifiers.npos)
            continue;
        const auto end = code.find_first_not_of(identifiers, pos + 4);
        const auto dimensions = code.substr(pos + 4, end - pos - 4);
        const auto dimension = [](char c) { return c >= '2' && c <= '4'; };
        if (!dimensions.empty() && !(dimensions.size() == 1 && dimension(dimensions[0]))
            && !(dimensions.size() == 3 && dimension(dimensions[0]) && dimensions[1] == 'x' && dimension(dimensions[2])))
            continue;
        return pos;
    }
    return code.npos;
}

bool hasHalfVertexOutput(std::string_view code)
{
    const auto begin = code.find("struct xlatMtlShaderOutput1 {");
    if (begin == code.npos)
        return false;
    const auto end = code.find("};", begin);
    return end != code.npos && findHalfType(code.substr(begin, end - begin), 0) != code.npos;
}

// Widen the generated types and their constructors together. Changing just the declaration
// leaves illegal half4 assignments. Never change a reflected uniform's storage.
std::string fullPrecisionSource(std::string_view code)
{
    std::string result;
    result.reserve(code.size());
    size_t begin = 0;
    for (auto pos = findHalfType(code, 0); pos != code.npos; pos = findHalfType(code, begin))
    {
        result.append(code.substr(begin, pos - begin));
        result.append("float");
        begin = pos + 4;
    }
    result.append(code.substr(begin));
    return result;
}

} // namespace

MTLExecutor::ShaderStageResource& MTLExecutor::shaderFor(ShaderStage stage, const std::string& source)
{
    const bool vertex = stage == ShaderStage::VERTEX;
    auto [entry, isNew] = _shaders[vertex ? 0 : 1].try_emplace(source);
    auto& shader = entry->second;
    if (!isNew)
        return shader;

    if (!_translator)
        _translator = glslopt_initialize(kGlslTargetMetal);
    // The translator defaults to desktop GLSL 1.10, which has no gl_PointCoord.
    std::string text = source;
    if (!vertex)
    {
        const auto version = text.find("#version");
        if (version != std::string::npos && text.find_first_not_of(" \r\t\n") == version)
        {
            const auto end = text.find('\n', version);
            if (end != std::string::npos)
                text.insert(end + 1, "#define METAL\n");
        }
        else
            text.insert(0, text.find("gl_PointCoord") == std::string::npos ? "#define METAL\n" : "#version 120\n#define METAL\n");
    }
    auto translated = glslopt_optimize(_translator, vertex ? kGlslOptShaderVertex : kGlslOptShaderFragment, text.c_str(), 0);
    if (!translated || !glslopt_get_status(translated))
    {
        shader.log = "cannot translate a shader to Metal: " + std::string(translated ? glslopt_get_log(translated) : "out of memory");
        if (translated)
            glslopt_shader_delete(translated);
        return shader;
    }

    const char* name = nullptr;
    glslopt_basic_type type;
    glslopt_precision precision;
    int vectorSize = 0, matrixSize = 0, arraySize = 0, location = 0;

    const int uniformCount = glslopt_shader_get_uniform_count(translated);
    bool hasNarrowUniform = false;
    shader.uniformBytes = static_cast<uint32_t>(glslopt_shader_get_uniform_total_size(translated));
    for (int i = 0; i < uniformCount; ++i)
    {
        int end = static_cast<int>(shader.uniformBytes);
        if (i + 1 < uniformCount)
            glslopt_shader_get_uniform_desc(translated, i + 1, &name, &type, &precision, &vectorSize, &matrixSize, &arraySize, &end);
        glslopt_shader_get_uniform_desc(translated, i, &name, &type, &precision, &vectorSize, &matrixSize, &arraySize, &location);
        hasNarrowUniform |= type == kGlslTypeFloat && precision != kGlslPrecHigh;
        UniformInfo info;
        info.count = std::max(arraySize, 1);
        info.location = location; // the byte offset, which is what the main thread writes to
        info.bufferOffset = static_cast<unsigned int>(location);
        info.isArray = arraySize > 0;
        info.size = static_cast<unsigned int>(end - location);
        info.type = static_cast<unsigned int>(type);
        info.isMatrix = matrixSize > 1;
        info.needConvert = vectorSize == 3; // a float3 takes the space of a float4
        info.componentSize = type == kGlslTypeBool ? 1 : 4;
        shader.uniforms.emplace_back(name, info);
    }
    // After the uniforms: both start at 0, and a location has to find the uniform first.
    const int textureCount = glslopt_shader_get_texture_count(translated);
    for (int i = 0; i < textureCount; ++i)
    {
        glslopt_shader_get_texture_desc(translated, i, &name, &type, &precision, &vectorSize, &matrixSize, &arraySize, &location);
        const auto count = static_cast<uint32_t>(std::max(arraySize, 1));
        if (location < 0 || count > MAX_TEXTURE_UNITS || static_cast<uint32_t>(location) > MAX_TEXTURE_UNITS - count)
        {
            shader.log = "invalid Metal texture binding for " + std::string(name) + " at " + std::to_string(location);
            glslopt_shader_delete(translated);
            return shader;
        }
        UniformInfo info;
        info.count = std::max(arraySize, 1);
        info.location = location;
        info.isArray = arraySize > 0;
        shader.uniforms.emplace_back(name, info);
        shader.samplers.push_back({location, count, type == kGlslTypeTexCube});
    }
    if (vertex)
    {
        const int inputCount = glslopt_shader_get_input_count(translated);
        for (int i = 0; i < inputCount; ++i)
        {
            glslopt_shader_get_input_desc(translated, i, &name, &type, &precision, &vectorSize, &matrixSize, &arraySize, &location);
            AttributeBindInfo info;
            info.attributeName = name;
            info.location = location;
            shader.attributes.push_back(info);
        }
    }

    NSError* problem = nil;
    const char* generated = glslopt_get_output(translated);
    std::string promoted;
    const bool halfPosition = vertex && std::strstr(generated, "half4 gl_Position [[position]]");
    // Each stage is translated independently. A sample can narrow a default highp varying
    // to half in the vertex stage while its fragment input stays float. Some drivers accept
    // that pipeline and hang at draw time. Respect explicit precision in custom shaders.
    const char* original = vertex && hasHalfVertexOutput(generated) ? glslopt_get_raw_output(translated) : nullptr;
    const bool inferredHalf = original && !hasHalfVertexOutput(original);
    // Shader variants can prepend feature defines to the same precision declaration.
    const bool highpColor = !vertex && source.find(CC_PRECISION_STATEMENT("highp")) != std::string::npos;
    if (!hasNarrowUniform && (halfPosition || inferredHalf || highpColor))
    {
        promoted = fullPrecisionSource(generated);
        generated = promoted.c_str();
    }
    NSString* metal = [NSString stringWithUTF8String:generated];
    Owned<id<MTLLibrary>> library([_device.get() newLibraryWithSource:metal options:nil error:&problem]);
    glslopt_shader_delete(translated);
    if (library)
        shader.function = Owned<id<MTLFunction>>([library.get() newFunctionWithName:vertex ? @"xlatMtlMain1" : @"xlatMtlMain2"]);
    if (!shader.function)
        shader.log = "cannot compile a translated shader: " + std::string(problem ? problem.localizedDescription.UTF8String : "its main function is missing");
    return shader;
}

bool MTLExecutor::createProgram(Program& program, const ProgramSource& source, ProgramReflection& reflection)
{
    if (!reflection.linked)
        inspectProgram(source, reflection);
    if (!reflection.linked)
    {
        error(reflection.log);
        return false;
    }
    const std::pair<ShaderStage, const std::string&> stages[] = {{ShaderStage::VERTEX, source.vertex}, {ShaderStage::FRAGMENT, source.fragment}};
    for (const auto& [stage, text] : stages)
    {
        const auto& shader = shaderFor(stage, text);
        (stage == ShaderStage::VERTEX ? program.vertex : program.fragment) = shader.function.get();
        for (const auto& sampler : shader.samplers)
            program.addSampler(stage, sampler.location, sampler.count, sampler.isCube);
    }
    for (const auto& attribute : reflection.attributes)
    {
        if (attribute.location < 0)
            continue;
        if (static_cast<uint32_t>(attribute.location) >= MAX_VERTEX_ATTRIBUTES)
        {
            error("vertex attribute outside the supported layout: " + attribute.attributeName);
            return false;
        }
        program.attributes |= 1u << attribute.location;
    }
    return program.vertex && program.fragment;
}

// Compiling does not use the GPU, so this is allowed in the background.
bool MTLExecutor::inspectProgram(const ProgramSource& source, ProgramReflection& reflection)
{
    const auto& vertex = shaderFor(ShaderStage::VERTEX, source.vertex);
    const auto& fragment = shaderFor(ShaderStage::FRAGMENT, source.fragment);
    reflection.separateStages = true;
    reflection.log = vertex.log + fragment.log;
    reflection.linked = vertex.function && fragment.function;
    if (!reflection.linked)
        return true;
    reflection.vertexUniforms = vertex.uniforms;
    reflection.fragmentUniforms = fragment.uniforms;
    reflection.vertexUniformBytes = vertex.uniformBytes;
    reflection.fragmentUniformBytes = fragment.uniformBytes;
    reflection.attributes = vertex.attributes;
    return true;
}

void MTLExecutor::releaseProgram(ProgramHandle handle, Program&)
{
    std::erase_if(_pipelines, [&](const auto& item) { return item.first.program == handle; });
    _encoded.pipeline = nil;
}

const MTLExecutor::Pipeline& MTLExecutor::pipelineFor(const ResolvedDraw& draw)
{
    const auto& command = draw.command;
    const auto& state = *command.state;
    PipelineKey key;
    key.program = command.program;
    key.layout = command.layout ? command.layout->id : 0;
    key.color = _colorFormat;
    key.depth = _depthFormat;
    key.stencil = _stencilFormat;
    key.writeMask = draw.writesColor() ? state.writeMask : ColorWriteMask::NONE;
    if (state.blendEnabled)
    {
        key.blendEnabled = 1;
        key.rgbOperation = state.rgbBlendOperation;
        key.alphaOperation = state.alphaBlendOperation;
        key.sourceRGB = state.sourceRGBBlendFactor;
        key.destinationRGB = state.destinationRGBBlendFactor;
        key.sourceAlpha = state.sourceAlphaBlendFactor;
        key.destinationAlpha = state.destinationAlphaBlendFactor;
    }

    auto [entry, isNew] = _pipelines.try_emplace(key);
    if (!isNew)
        return entry->second; // A failed pipeline was already reported.

    MTLRenderPipelineDescriptor* descriptor = [[[MTLRenderPipelineDescriptor alloc] init] autorelease];
    descriptor.vertexFunction = draw.program.vertex;
    descriptor.fragmentFunction = draw.program.fragment;
    if (command.layout && command.layout->stride)
    {
        MTLVertexDescriptor* vertices = [MTLVertexDescriptor vertexDescriptor];
        auto missing = draw.program.attributes;
        for (uint32_t i = 0; i < command.layout->attributeCount; ++i)
        {
            const auto& attribute = command.layout->attributes[i];
            missing &= ~(1u << attribute.index);
            vertices.attributes[attribute.index].format = toVertexFormat(attribute.format, attribute.normalized != 0);
            vertices.attributes[attribute.index].offset = attribute.offset;
            vertices.attributes[attribute.index].bufferIndex = VERTEX_BUFFER_INDEX;
        }
        vertices.layouts[VERTEX_BUFFER_INDEX].stride = command.layout->stride;
        vertices.layouts[VERTEX_BUFFER_INDEX].stepFunction = command.layout->stepMode == VertexStepMode::VERTEX ? MTLVertexStepFunctionPerVertex : MTLVertexStepFunctionPerInstance;
        if (missing)
        {
            // Missing inputs have the same constant value for every vertex and instance.
            entry->second.usesDefaultAttribute = true;
            auto layout = vertices.layouts[DEFAULT_ATTRIBUTE_INDEX];
            layout.stride = sizeof(float) * 4;
            layout.stepFunction = MTLVertexStepFunctionConstant;
            layout.stepRate = 0;
            for (unsigned int i = 0; missing; ++i, missing >>= 1)
            {
                if (!(missing & 1))
                    continue;
                vertices.attributes[i].format = MTLVertexFormatFloat4;
                vertices.attributes[i].bufferIndex = DEFAULT_ATTRIBUTE_INDEX;
            }
        }
        descriptor.vertexDescriptor = vertices;
    }
    if (key.color != MTLPixelFormatInvalid)
    {
        MTLRenderPipelineColorAttachmentDescriptor* color = descriptor.colorAttachments[0];
        color.pixelFormat = key.color;
        color.writeMask = toWriteMask(key.writeMask);
        color.blendingEnabled = key.blendEnabled != 0;
        if (key.blendEnabled)
        {
            color.rgbBlendOperation = toBlendOperation(key.rgbOperation);
            color.alphaBlendOperation = toBlendOperation(key.alphaOperation);
            color.sourceRGBBlendFactor = toBlendFactor(key.sourceRGB);
            color.destinationRGBBlendFactor = toBlendFactor(key.destinationRGB);
            color.sourceAlphaBlendFactor = toBlendFactor(key.sourceAlpha);
            color.destinationAlphaBlendFactor = toBlendFactor(key.destinationAlpha);
        }
    }
    descriptor.depthAttachmentPixelFormat = key.depth;
    descriptor.stencilAttachmentPixelFormat = key.stencil;

    NSError* problem = nil;
    entry->second.state = Owned<id<MTLRenderPipelineState>>([_device.get() newRenderPipelineStateWithDescriptor:descriptor error:&problem]);
    if (!entry->second.state)
        error("cannot create a pipeline: " + std::string(problem ? problem.localizedDescription.UTF8String : "unknown reason"));
    return entry->second;
}

// ---- passes ----------------------------------------------------------------------------------------

bool MTLExecutor::acquireDrawable()
{
    if (!_drawable && !_drawableIsMissing)
    {
        _window.applyDrawableSize();
        _drawable = Owned<id<CAMetalDrawable>>::retain([_window.getLayer() nextDrawable]);
        _drawableIsNew = static_cast<bool>(_drawable);
        _drawableIsMissing = !_drawable; // the system has none within a second, for example without a visible window
    }
    return static_cast<bool>(_drawable);
}

bool MTLExecutor::beginPass(const PassTarget& target, Texture* colorTexture, Texture* depthStencilTexture, const PassClear& wanted)
{
    auto clear = wanted;
    MTLRenderPassDescriptor* descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
    id<MTLTexture> color = nil, depth = nil, stencil = nil;
    if (target.isWindow)
    {
        if (!acquireDrawable())
            return false;
        color = _drawable.get().texture;
        id<MTLTexture> shared = _windowDepthStencil.get();
        if (!shared || shared.width != color.width || shared.height != color.height)
        {
            MTLTextureDescriptor* size = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:_depthStencilFormat width:color.width height:color.height mipmapped:NO];
            size.usage = MTLTextureUsageRenderTarget;
            size.storageMode = MTLStorageModePrivate;
            _windowDepthStencil = Owned<id<MTLTexture>>([_device.get() newTextureWithDescriptor:size]);
            clear.depth = clear.stencil = true; // its content is undefined
        }
        depth = stencil = _windowDepthStencil.get();
        if (_drawableIsNew)
        {
            _drawableIsNew = false;
            // So is that of a new drawable, and the last frame did not keep its depth. Without clears of the app the
            // defaults of PassClear apply.
            clear.color = clear.depth = clear.stencil = true;
        }
    }
    else
    {
        // Zeros a texture is still waiting for come with the start of the pass, unless it is cleared anyway. One that was never filled
        // gets them too, as with the other APIs.
        const auto needsZeros = [](const Texture& texture) { return texture.clearBeforeUse || !texture.isFilled; };
        if (colorTexture)
        {
            if (!colorTexture->hasAttachmentStorage() && !expandTexture(*colorTexture, colorTexture->hasLevels, true))
                return false;
            color = colorTexture->object.get();
            if (needsZeros(*colorTexture) && !clear.color)
            {
                clear.color = true;
                std::fill(std::begin(clear.colorValue), std::end(clear.colorValue), 0.0f);
            }
        }
        if (depthStencilTexture)
        {
            depth = target.usesDepth ? depthStencilTexture->object.get() : nil;
            stencil = target.usesStencil ? depthStencilTexture->object.get() : nil;
            if (needsZeros(*depthStencilTexture) && !clear.depth)
            {
                clear.depth = true;
                clear.depthValue = 0;
            }
            if (needsZeros(*depthStencilTexture) && !clear.stencil)
            {
                clear.stencil = true;
                clear.stencilValue = 0;
            }
        }
        for (auto texture : {colorTexture, depthStencilTexture})
        {
            if (!texture)
                continue;
            texture->clearBeforeUse = false;
            texture->lastUse = _serial;
        }
    }

    if (color)
    {
        MTLRenderPassColorAttachmentDescriptor* attachment = descriptor.colorAttachments[0];
        attachment.texture = color;
        attachment.loadAction = clear.color ? MTLLoadActionClear : MTLLoadActionLoad;
        attachment.clearColor = MTLClearColorMake(clear.colorValue[0], clear.colorValue[1], clear.colorValue[2], clear.colorValue[3]);
        attachment.storeAction = MTLStoreActionStore;
    }
    if (depth)
    {
        descriptor.depthAttachment.texture = depth;
        descriptor.depthAttachment.loadAction = clear.depth ? MTLLoadActionClear : MTLLoadActionLoad;
        descriptor.depthAttachment.clearDepth = clear.depthValue;
        descriptor.depthAttachment.storeAction = MTLStoreActionUnknown; // decided when the pass ends
    }
    if (stencil)
    {
        descriptor.stencilAttachment.texture = stencil;
        descriptor.stencilAttachment.loadAction = clear.stencil ? MTLLoadActionClear : MTLLoadActionLoad;
        descriptor.stencilAttachment.clearStencil = clear.stencilValue;
        descriptor.stencilAttachment.storeAction = MTLStoreActionUnknown;
    }

    endBlit();
    _encoder = Owned<id<MTLRenderCommandEncoder>>::retain([commandBuffer() renderCommandEncoderWithDescriptor:descriptor]);
    _colorFormat = color ? color.pixelFormat : MTLPixelFormatInvalid;
    _depthFormat = depth ? depth.pixelFormat : MTLPixelFormatInvalid;
    _stencilFormat = stencil ? stencil.pixelFormat : MTLPixelFormatInvalid;
    id<MTLTexture> any = color ? color : depth ? depth
                                               : stencil;
    _passWidth = static_cast<uint32_t>(any.width);
    _passHeight = static_cast<uint32_t>(any.height);
    _encoded = Encoded();
    return static_cast<bool>(_encoder);
}

void MTLExecutor::finishPass(PassEnd reason)
{
    // Nobody reads the window's depth after the frame, so it need not leave the GPU's tile memory.
    const auto store = reason == PassEnd::FRAME && passes().attachments().isWindow ? MTLStoreActionDontCare : MTLStoreActionStore;
    if (_depthFormat != MTLPixelFormatInvalid)
        [_encoder.get() setDepthStoreAction:store];
    if (_stencilFormat != MTLPixelFormatInvalid)
        [_encoder.get() setStencilStoreAction:store];
    [_encoder.get() endEncoding];
    _encoder = {};
    _encoded = Encoded();
}

// ---- drawing ---------------------------------------------------------------------------------------

id<MTLDepthStencilState> MTLExecutor::depthStencilFor(const ResolvedDraw& draw)
{
    const auto& state = *draw.command.state;
    const bool depthTest = draw.testsDepth(), stencilTest = draw.testsStencil();
    DepthStencilKey key;
    key.values[0] = static_cast<uint32_t>(depthTest ? state.depthCompare : CompareFunction::ALWAYS);
    key.values[1] = depthTest && state.depthWriteEnabled; // as in OpenGL, there are no depth writes without the test
    key.values[2] = stencilTest;
    if (stencilTest)
    {
        const DrawState::Stencil* faces[] = {&state.stencilFront, &state.stencilBack};
        auto value = &key.values[3];
        for (auto face : faces)
        {
            *value++ = static_cast<uint32_t>(face->stencilFail) | static_cast<uint32_t>(face->depthFail) << 8 | static_cast<uint32_t>(face->pass) << 16;
            *value++ = static_cast<uint32_t>(face->compare);
            *value++ = face->readMask;
            *value++ = face->writeMask;
        }
    }

    auto& object = _depthStencilStates[key];
    if (!object)
    {
        MTLDepthStencilDescriptor* descriptor = [[[MTLDepthStencilDescriptor alloc] init] autorelease];
        descriptor.depthCompareFunction = depthTest ? toCompareFunction(state.depthCompare) : MTLCompareFunctionAlways;
        descriptor.depthWriteEnabled = key.values[1] != 0;
        if (stencilTest)
        {
            auto fill = [](MTLStencilDescriptor* target, const DrawState::Stencil& face) {
                target.stencilFailureOperation = toStencilOperation(face.stencilFail);
                target.depthFailureOperation = toStencilOperation(face.depthFail);
                target.depthStencilPassOperation = toStencilOperation(face.pass);
                target.stencilCompareFunction = toCompareFunction(face.compare);
                target.readMask = face.readMask;
                target.writeMask = face.writeMask;
            };
            fill(descriptor.frontFaceStencil, state.stencilFront);
            fill(descriptor.backFaceStencil, state.stencilBack);
        }
        object = Owned<id<MTLDepthStencilState>>([_device.get() newDepthStencilStateWithDescriptor:descriptor]);
    }
    return object.get();
}

bool MTLExecutor::applyState(const ResolvedDraw& draw)
{
    const auto& state = *draw.command.state;
    const auto area = rules::scissorArea(state, _passWidth, _passHeight);
    if (area.isEmpty())
        return false; // An empty rectangle is an error.
    if (_encoded.state == &state && _encoded.stateTarget == passes().targetId())
        return true;

    // Metal counts rows from the top, the engine from the bottom.
    const MTLScissorRect scissor = {area.left, _passHeight - area.bottom - area.height, area.width, area.height};
    id<MTLRenderCommandEncoder> encoder = _encoder.get();
    [encoder setScissorRect:scissor];
    [encoder setViewport:MTLViewport{static_cast<double>(state.viewportX), static_cast<double>(_passHeight) - state.viewportY - static_cast<double>(state.viewportHeight),
                             static_cast<double>(state.viewportWidth), static_cast<double>(state.viewportHeight), 0.0, 1.0}];
    [encoder setCullMode:toCullMode(state.cullMode)];
    [encoder setFrontFacingWinding:state.winding == Winding::CLOCK_WISE ? MTLWindingClockwise : MTLWindingCounterClockwise];
    id<MTLDepthStencilState> depthStencil = depthStencilFor(draw);
    if (_encoded.depthStencil != depthStencil)
    {
        _encoded.depthStencil = depthStencil;
        [encoder setDepthStencilState:depthStencil];
    }
    if (draw.testsStencil())
        [encoder setStencilFrontReferenceValue:state.stencilFront.reference backReferenceValue:state.stencilBack.reference];
    _encoded.state = &state;
    _encoded.stateTarget = passes().targetId();
    return true;
}

void MTLExecutor::setUniforms(ShaderStage stage, const void* data, uint32_t size)
{
    if (!data || !size)
        return;
    id<MTLRenderCommandEncoder> encoder = _encoder.get();
    const bool vertex = stage == ShaderStage::VERTEX;
    if (size <= MAX_INLINE_UNIFORM_BYTES)
    {
        if (vertex)
            [encoder setVertexBytes:data length:size atIndex:UNIFORM_BUFFER_INDEX];
        else
            [encoder setFragmentBytes:data length:size atIndex:UNIFORM_BUFFER_INDEX];
    }
    else if (id<MTLBuffer> buffer = transientBuffer(data, size))
    {
        if (vertex)
            [encoder setVertexBuffer:buffer offset:0 atIndex:UNIFORM_BUFFER_INDEX];
        else
            [encoder setFragmentBuffer:buffer offset:0 atIndex:UNIFORM_BUFFER_INDEX];
    }
}

bool MTLExecutor::prepareTexture(Texture& texture)
{
    if (!texture.object)
        return false;
    // Clearing ends the pass, so it has to happen before one is opened for the draw.
    clearIfNeeded(texture);
    texture.lastUse = _serial;
    return true;
}

MTLExecutor::Texture& MTLExecutor::placeholder(bool isCube)
{
    auto& texture = _placeholders[isCube ? 1 : 0];
    if (!texture.object)
    {
        texture.type = isCube ? TextureType::TEXTURE_CUBE : TextureType::TEXTURE_2D;
        texture.format = PixelFormat::RGBA8888;
        texture.width = texture.height = 1;
        texture.object = newTexture(texture, false, false);
        texture.samplerState = samplerFor(texture.sampler, false);
        const uint8_t black[] = {0, 0, 0, 255};
        for (uint32_t face = 0; face < texture.faces(); ++face)
            [texture.object.get() replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 slice:face withBytes:black bytesPerRow:4 bytesPerImage:4];
    }
    return texture;
}

void MTLExecutor::setTextures(const ResolvedDraw& draw)
{
    // Also if they are the same as before: a new encoder has none.
    id<MTLRenderCommandEncoder> encoder = _encoder.get();
    for (const auto& entry : draw.program.samplers)
    {
        const int stage = entry.stage == ShaderStage::VERTEX ? 0 : 1;
        for (uint32_t i = 0; i < entry.count; ++i)
        {
            const auto index = static_cast<uint32_t>(entry.location) + i;
            const auto& texture = *draw.images[entry.first + i].texture;
            id<MTLTexture> object = texture.object.get();
            id<MTLSamplerState> sampler = texture.samplerState;
            if (_encoded.textures[stage][index] != object)
            {
                _encoded.textures[stage][index] = object;
                if (stage == 0)
                    [encoder setVertexTexture:object atIndex:index];
                else
                    [encoder setFragmentTexture:object atIndex:index];
            }
            if (_encoded.samplers[stage][index] != sampler)
            {
                _encoded.samplers[stage][index] = sampler;
                if (stage == 0)
                    [encoder setVertexSamplerState:sampler atIndex:index];
                else
                    [encoder setFragmentSamplerState:sampler atIndex:index];
            }
        }
    }
}

void MTLExecutor::draw(const ResolvedDraw& draw)
{
    const auto& command = draw.command;
    if (!applyState(draw))
        return;
    const auto& description = pipelineFor(draw);
    id<MTLRenderPipelineState> pipeline = description.state.get();
    if (!pipeline)
        return;

    id<MTLRenderCommandEncoder> encoder = _encoder.get();
    if (_encoded.pipeline != pipeline)
    {
        _encoded.pipeline = pipeline;
        [encoder setRenderPipelineState:pipeline];
    }
    if (description.usesDefaultAttribute && !_encoded.hasDefaultAttribute)
    {
        constexpr float value[] = {0, 0, 0, 1};
        [encoder setVertexBytes:value length:sizeof(value) atIndex:DEFAULT_ATTRIBUTE_INDEX];
        _encoded.hasDefaultAttribute = true;
    }
    if (_encoded.vertexBuffer != draw.vertexBuffer.object.get())
    {
        _encoded.vertexBuffer = draw.vertexBuffer.object.get();
        [encoder setVertexBuffer:_encoded.vertexBuffer offset:0 atIndex:VERTEX_BUFFER_INDEX];
    }
    draw.vertexBuffer.lastUse = _serial;
    setUniforms(ShaderStage::VERTEX, command.vertexUniforms, command.vertexUniformBytes);
    setUniforms(ShaderStage::FRAGMENT, command.fragmentUniforms, command.fragmentUniformBytes);
    setTextures(draw);

    const auto primitive = toPrimitiveType(command.primitive);
    if (draw.indexBuffer)
    {
        draw.indexBuffer->lastUse = _serial;
        [encoder drawIndexedPrimitives:primitive
                            indexCount:draw.count
                             indexType:command.indexFormat == IndexFormat::U_SHORT ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32
                           indexBuffer:draw.indexBuffer->object.get()
                     indexBufferOffset:command.start];
    }
    else
    {
        [encoder drawPrimitives:primitive vertexStart:command.start vertexCount:draw.count];
    }
}

// ---- reading back ----------------------------------------------------------------------------------

bool MTLExecutor::readPixels(id<MTLTexture> texture, const MTLRegion& region, bool flip, ReadbackResult& result)
{
    const bool bgra = texture.pixelFormat == MTLPixelFormatBGRA8Unorm;
    if (!bgra && texture.pixelFormat != MTLPixelFormatRGBA8Unorm)
    {
        errorOnce("only textures with 8 bits for each of red, green, blue and alpha can be read back");
        return false;
    }
    const NSUInteger width = region.size.width, height = region.size.height, rowBytes = width * 4;
    auto buffer = acquireBuffer(rowBytes * height);
    auto memory = allocatePixels(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    const auto pixels = memory.get();
    if (!buffer || !pixels)
        return false;
    [blitEncoder(_serial) copyFromTexture:texture
                              sourceSlice:0
                              sourceLevel:0
                             sourceOrigin:region.origin
                               sourceSize:region.size
                                 toBuffer:buffer.get()
                        destinationOffset:0
                   destinationBytesPerRow:rowBytes
                 destinationBytesPerImage:rowBytes * height];
    commitAndWait();

    if (!_lastCommitted || _lastCommitted.get().status != MTLCommandBufferStatusCompleted)
        return false; // Failed copies leave the readback buffer uninitialized or containing an earlier frame.

    const auto source = static_cast<const unsigned char*>(buffer.get().contents);
    for (NSUInteger row = 0; row < height; ++row)
    {
        auto target = &pixels[(flip ? height - 1 - row : row) * rowBytes];
        std::memcpy(target, source + row * rowBytes, rowBytes);
        if (bgra)
            for (NSUInteger x = 0; x < rowBytes; x += 4)
                std::swap(target[x], target[x + 2]);
    }
    recycleBuffer(std::move(buffer), _serial - 1);
    result.width = width;
    result.height = height;
    result.pixels = std::move(memory);
    return true;
}

void MTLExecutor::readTexture(Texture& texture, const ReadTextureCommand& command)
{
    if (!texture.object)
        return;
    clearIfNeeded(texture);
    // Convert the rectangle as well as its row order. Flipping rows alone selects the wrong part of a larger target.
    const bool target = texture.hasAttachmentStorage();
    const auto y = target ? texture.height - command.y - command.height : command.y;
    readPixels(texture.object.get(), MTLRegionMake2D(command.x, y, command.width, command.height), target != bool(command.flip), *command.result);
}

void MTLExecutor::captureScreen(const CaptureScreenCommand& command)
{
    if (!_drawable)
        return errorOnce("there is no frame to capture");
    id<MTLTexture> texture = _drawable.get().texture;
    // Its area starts at the bottom, the rows of the texture at the top.
    const NSUInteger width = std::min<NSUInteger>(command.width, texture.width), height = std::min<NSUInteger>(command.height, texture.height);
    if (texture.framebufferOnly)
        errorOnce("the screen can only be captured in a frame that starts after the request");
    else
        readPixels(texture, MTLRegionMake2D(0, texture.height - height, width, height), false, *command.result);
    _window.getLayer().framebufferOnly = YES;
}

void MTLExecutor::setFrameBufferOnly(bool only)
{
    _window.getLayer().framebufferOnly = only ? YES : NO; // from the next drawable on
}

// ---- others ----------------------------------------------------------------------------------------

void MTLExecutor::callNative(const NativeCall& call, std::span<Texture* const> textures, std::span<Buffer* const> buffers)
{
    std::vector<id<MTLTexture>> textureObjects;
    std::vector<id<MTLBuffer>> bufferObjects;
    for (const auto texture : textures)
        textureObjects.push_back(texture && prepareTexture(*texture) ? texture->object.get() : nil);
    for (const auto buffer : buffers)
    {
        if (buffer)
            buffer->lastUse = _serial;
        bufferObjects.push_back(buffer ? buffer->object.get() : nil);
    }
    openPass();
    call.execute(NativeRenderContextMTL(_device.get(), commandBuffer(), _encoder.get(), std::move(textureObjects), std::move(bufferObjects)));
    forgetState();
}

void MTLExecutor::present()
{
    if (_drawable)
        [commandBuffer() presentDrawable:_drawable.get()];
    commit();
    _drawable = {};
    _drawableIsMissing = false;
    trimBuffers();
}

CC_BACKEND_END
