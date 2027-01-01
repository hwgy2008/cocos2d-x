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

#include "renderer/backend/Handle.h"
#include "renderer/backend/Types.h"

#include <array>
#include <concepts>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

CC_BACKEND_BEGIN

/**
 * The commands a frame packet carries from the main thread to an executor.
 *
 * Commands are plain data. Pointers inside them refer to memory owned by the same packet, or to immutable
 * data that outlives every packet, so an executor may read them until it returns from the packet.
 * To add a command: define the struct, list it in CommandTypes, and implement execute() in every executor;
 * a missing execute() does not compile.
 */
struct CommandHeader
{
    uint32_t type = 0; ///< Index in CommandTypes.
    uint32_t size = 0; ///< Bytes to the next command, header included.
};

constexpr uint32_t MAX_VERTEX_ATTRIBUTES = 16;

/** Immutable after creation and kept until the device closes; equal layouts share one instance. */
struct VertexLayoutData
{
    struct Attribute
    {
        uint32_t index;
        VertexFormat format;
        uint32_t offset;
        uint32_t normalized;
        bool operator==(const Attribute&) const = default;
    };
    uint32_t id = 0; ///< Unique per layout content.
    uint32_t stride = 0;
    VertexStepMode stepMode = VertexStepMode::VERTEX;
    uint32_t attributeCount = 0;
    std::array<Attribute, MAX_VERTEX_ATTRIBUTES> attributes{};
};

/** Everything fixed-function a draw depends on. Only 4-byte members, so equality is a byte comparison. */
struct DrawState
{
    struct Stencil
    {
        StencilOperation stencilFail;
        StencilOperation depthFail;
        StencilOperation pass;
        CompareFunction compare;
        uint32_t readMask;
        uint32_t writeMask;
        uint32_t reference;
    };

    int32_t viewportX, viewportY;
    uint32_t viewportWidth, viewportHeight;

    uint32_t scissorEnabled;
    float scissorX, scissorY, scissorWidth, scissorHeight;

    CullMode cullMode;
    Winding winding;
    float lineWidth;

    uint32_t blendEnabled;
    ColorWriteMask writeMask;
    BlendOperation rgbBlendOperation, alphaBlendOperation;
    BlendFactor sourceRGBBlendFactor, destinationRGBBlendFactor;
    BlendFactor sourceAlphaBlendFactor, destinationAlphaBlendFactor;

    uint32_t depthTestEnabled;
    uint32_t depthWriteEnabled;
    CompareFunction depthCompare;
    uint32_t stencilTestEnabled;
    Stencil stencilFront;
    Stencil stencilBack;
};
static_assert(sizeof(DrawState) == 38 * 4, "DrawState must not contain padding");

struct TextureBinding
{
    TextureHandle texture;
    int32_t location;
    uint32_t slot;
    uint16_t element;      ///< Position inside a sampler array.
    uint16_t elementCount; ///< Size of the sampler array, 1 for a single sampler.
    ShaderStage stage;
};

/** What an executor learns from linking a program. Written by it once, before the packet completes. */
struct ProgramReflection
{
    bool linked = false;
    bool separateStages = false; ///< Vertex and fragment stage have their own uniform buffer and bindings.
    std::string log;
    std::vector<std::pair<std::string, UniformInfo>> vertexUniforms;
    std::vector<std::pair<std::string, UniformInfo>> fragmentUniforms;
    uint32_t vertexUniformBytes = 0;
    uint32_t fragmentUniformBytes = 0;
    std::vector<AttributeBindInfo> attributes;
};

struct ProgramSource
{
    std::string vertex;
    std::string fragment;
};

/** Filled by an executor, read on the main thread after the packet has completed. */
struct ReadbackResult
{
    std::function<void(const std::shared_ptr<void>&, std::size_t, std::size_t)> callback; ///< Main thread only.
    std::shared_ptr<void> pixels; ///< The callback may keep them, nobody else does.
    std::size_t width = 0;
    std::size_t height = 0;
};

class NativeRenderContext;

struct NativeCall
{
    std::function<void(const NativeRenderContext&)> execute;
    std::vector<TextureHandle> textures;
    std::vector<BufferHandle> buffers;
};

struct CreateBufferCommand
{
    CommandHeader header;
    BufferHandle buffer;
    uint32_t capacity;
    BufferType type;
    BufferUsage usage;
};

struct UpdateBufferCommand
{
    CommandHeader header;
    BufferHandle buffer;
    const void* data;
    uint32_t offset;
    uint32_t size;
    int32_t payload;    ///< Payload to release after use, -1 when the data lives in the packet.
    uint32_t replaceAll; ///< The buffer's whole content is replaced and becomes `size` bytes.
    uint32_t streamChunk; ///< Which of FramePacket::streamChunks() has the data. Only for BufferUsage::STREAM.
};

struct DestroyBufferCommand
{
    CommandHeader header;
    BufferHandle buffer;
};

/** Defines or redefines a texture. Its content is undefined until the first upload. */
struct CreateTextureCommand
{
    CommandHeader header;
    TextureHandle texture;
    TextureType type;
    PixelFormat format;
    TextureUsage usage;
    uint32_t width;
    uint32_t height;
    uint32_t bitsPerElement;
    SamplerDescriptor sampler;
};

struct UploadTextureCommand
{
    CommandHeader header;
    TextureHandle texture;
    const void* data; ///< nullptr fills the level with zeros.
    uint32_t size;
    int32_t payload;
    uint32_t level;
    uint32_t face; ///< Cube face, 0 for a 2D texture.
    uint32_t x, y, width, height;
    uint32_t wholeLevel; ///< Defines the level instead of updating a part of it.
    uint32_t compressed;
};

struct UpdateSamplerCommand
{
    CommandHeader header;
    TextureHandle texture;
    SamplerDescriptor sampler;
};

struct GenerateMipmapsCommand
{
    CommandHeader header;
    TextureHandle texture;
};

struct DestroyTextureCommand
{
    CommandHeader header;
    TextureHandle texture;
};

struct CreateProgramCommand
{
    CommandHeader header;
    ProgramHandle program;
    const ProgramSource* source;
    ProgramReflection* reflection; ///< Filled in the first time. After that the main thread keeps using what it says.
};

struct DestroyProgramCommand
{
    CommandHeader header;
    ProgramHandle program;
};

/** Ends the previous pass and starts one on the given attachments. Invalid handles mean the window's. */
struct BeginPassCommand
{
    CommandHeader header;
    TextureHandle color, depth, stencil;
    uint32_t useColor, useDepth, useStencil;
    uint32_t clearColor, clearDepth, clearStencil;
    float colorValue[4];
    float depthValue;
    uint32_t stencilValue;
};

/** Self-contained: no draw depends on state set by an earlier one, so passes can be translated separately. */
struct DrawCommand
{
    CommandHeader header;
    ProgramHandle program;
    BufferHandle vertexBuffer;
    BufferHandle indexBuffer;
    const VertexLayoutData* layout;
    const DrawState* state;
    const void* vertexUniforms;
    const void* fragmentUniforms;
    const TextureBinding* textures;
    uint32_t vertexUniformBytes;
    uint32_t fragmentUniformBytes;
    uint32_t textureCount;
    PrimitiveType primitive;
    IndexFormat indexFormat;
    uint32_t indexed;
    uint32_t start; ///< First vertex, or byte offset into the index buffer.
    uint32_t count;
};

struct ReadTextureCommand
{
    CommandHeader header;
    TextureHandle texture;
    uint32_t x, y, width, height;
    uint32_t flip;
    ReadbackResult* result;
};

/** Reads back the pass that is current, using the viewport of its last draw. */
struct CaptureScreenCommand
{
    CommandHeader header;
    uint32_t width, height;
    ReadbackResult* result;
};

struct SetFrameBufferOnlyCommand
{
    CommandHeader header;
    uint32_t frameBufferOnly;
};

struct NativeCallCommand
{
    CommandHeader header;
    const NativeCall* call;
};

/** The end of a frame. Every frame has one, also if the view shows the frames itself: what is kept for some frames counts them. */
struct PresentCommand
{
    CommandHeader header;
};

template <typename... Ts>
struct TypeList
{
    static constexpr uint32_t size = sizeof...(Ts);
    template <typename T>
    static consteval uint32_t indexOf()
    {
        uint32_t index = 0;
        const bool found = ((std::is_same_v<T, Ts> || (++index, false)) || ...);
        return found ? index : throw "command type is not listed in CommandTypes";
    }
};

using CommandTypes = TypeList<
    CreateBufferCommand, UpdateBufferCommand, DestroyBufferCommand,
    CreateTextureCommand, UploadTextureCommand, UpdateSamplerCommand, GenerateMipmapsCommand, DestroyTextureCommand,
    CreateProgramCommand, DestroyProgramCommand,
    BeginPassCommand, DrawCommand, ReadTextureCommand, CaptureScreenCommand,
    SetFrameBufferOnlyCommand, NativeCallCommand, PresentCommand>;

template <typename T>
concept Command = std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T> && alignof(T) <= 16 && std::same_as<decltype(T::header), CommandHeader> && (CommandTypes::indexOf<T>() < CommandTypes::size);

CC_BACKEND_END
