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

#include "Macros.h"
#include "Types.h"
#include "DepthStencilState.h"
#include "ProgramState.h"
#include "RenderPassDescriptor.h"
#include "VertexLayout.h"

#include <functional>
#include <memory>
#include <vector>

CC_BACKEND_BEGIN

class Buffer;
class NativeRenderContext;
class TextureBackend;
struct DrawState;

/**
 * @addtogroup _backend
 * @{
 */

/**
 * @brief Records draws into the current frame packet.
 * All state set here is copied when a draw is recorded, so it may be changed or freed right afterwards.
 */
class CC_DLL CommandBuffer : public cocos2d::Ref
{
public:
    /// @name Setters & Getters
    /**
     * @brief Indicate the begining of a frame. Waits until the previous frames are far enough.
     */
    void beginFrame();

    /**
     * Begin a render pass, initial color, depth and stencil attachment.
     * @param descriptor Specifies a group of render targets that hold the results of a render pass.
     */
    void beginRenderPass(const RenderPassDescriptor& descriptor);

    /**
     * Fixed-function state
     * @param x The x coordinate of the upper-left corner of the viewport.
     * @param y The y coordinate of the upper-left corner of the viewport.
     * @param w The width of the viewport, in pixels.
     * @param h The height of the viewport, in pixels.
     */
    void setViewport(int x, int y, unsigned int w, unsigned int h);

    /**
     * Fixed-function state
     * @param mode Controls if primitives are culled when front facing, back facing, or not culled at all.
     */
    void setCullMode(CullMode mode);

    /**
     * Fixed-function state
     * @param winding The winding order of front-facing primitives.
     */
    void setWinding(Winding winding);

    /**
     * Fixed-function state
     * @param blend Specifies how fragments are combined with the render target.
     */
    void setBlend(const BlendDescriptor& blend);

    /**
     * Set depthStencil status
     * @param descriptor Specifies the depth and stencil status, nullptr disables both tests.
     */
    void setDepthStencil(const DepthStencilDescriptor* descriptor);

    /**
     * Set a global buffer for all vertex shaders at the given bind point index 0.
     * @param buffer The vertex buffer to be setted in the buffer argument table.
     */
    void setVertexBuffer(Buffer* buffer) { _vertexBuffer = buffer; }

    /**
     * Set unifroms and textures
     * @param programState A programState object that hold the uniform and texture data.
     */
    void setProgramState(ProgramState* programState) { _programState = programState; }

    /**
     * Set indexes when drawing primitives with index list
     * @ buffer A buffer object that the device will read indexes from.
     * @ see `drawElements(PrimitiveType primitiveType, IndexFormat indexType, unsigned int count, unsigned int offset)`
     */
    void setIndexBuffer(Buffer* buffer) { _indexBuffer = buffer; }

    /**
     * Draw primitives without an index list.
     * @param primitiveType The type of primitives that elements are assembled into.
     * @param start For each instance, the first index to draw
     * @param count For each instance, the number of indexes to draw
     * @see `drawElements(PrimitiveType primitiveType, IndexFormat indexType, unsigned int count, unsigned int offset)`
     */
    void drawArrays(PrimitiveType primitiveType, std::size_t start, std::size_t count);

    /**
     * Draw primitives with an index list.
     * @param primitiveType The type of primitives that elements are assembled into.
     * @param indexType The type if indexes, either 16 bit integer or 32 bit integer.
     * @param count The number of indexes to read from the index buffer for each instance.
     * @param offset Byte offset within indexBuffer to start reading indexes from.
     * @see `setIndexBuffer(Buffer* buffer)`
     * @see `drawArrays(PrimitiveType primitiveType, unsigned int start,  unsigned int count)`
    */
    void drawElements(PrimitiveType primitiveType, IndexFormat indexType, std::size_t count, std::size_t offset);

    /**
     * Forgets the buffers and the program state of the last draw.
     */
    void endRenderPass();

    /**
     * Shows the frame if the window is driven by the renderer. Call after the last draw of a frame.
     */
    void present();

    /**
     * Hands the recorded frame over to be executed as soon as possible.
     */
    void endFrame();

    /**
     * Fixed-function state
     * @param lineWidth Specifies the width of rasterized lines.
     */
    void setLineWidth(float lineWidth);

    /**
     * Fixed-function state
     * @param x, y Specifies the lower left corner of the scissor box
     * @param wdith Specifies the width of the scissor box
     * @param height Specifies the height of the scissor box
     */
    void setScissorRect(bool isEnabled, float x, float y, float width, float height);

    /**
     * Get a screen snapshot
     * @param callback A callback to deal with screen snapshot image. Called once on the main thread at the start of
     *                 a later frame, with nullptr and a size of 0 when reading failed. It may keep the pixels.
     */
    void captureScreen(std::function<void(const std::shared_ptr<void>&, int, int)> callback, uint32_t width, uint32_t height);

    /**
     * Runs native graphics code between the draws recorded before and after it.
     * @param textures, buffers Objects whose native names the code needs. They are kept alive until it has run.
     */
    void callNative(const std::vector<TextureBackend*>& textures, const std::vector<Buffer*>& buffers, const std::function<void(const NativeRenderContext&)>& execute);

    /**
     * Update both front and back stencil reference value.
     * @param value Specifies stencil reference value.
     */
    void setStencilReferenceValue(unsigned int value);

    /**
     * Update stencil reference value.
     * @param frontRef Specifies front stencil reference value.
     * @param backRef Specifies back stencil reference value.
     */
    void setStencilReferenceValue(unsigned int frontRef, unsigned int backRef);

private:
    friend class Device;
    CommandBuffer();
    virtual ~CommandBuffer();

    void draw(PrimitiveType primitiveType, bool indexed, IndexFormat indexFormat, std::size_t start, std::size_t count);
    void recordPass(const RenderPassDescriptor& descriptor);

    std::unique_ptr<DrawState> _state;          ///< What the next draw uses.
    std::unique_ptr<DrawState> _recordedState;  ///< Copy of what _sharedState points to.
    const DrawState* _sharedState = nullptr;    ///< Last state stored in the packet with serial _statePacket.
    uint64_t _statePacket = 0;
    bool _stateChanged = true;           ///< _state was written to since it was last compared with _recordedState.

    RenderPassDescriptor _pass;          ///< Attachments of the next draw.
    bool _passChanged = true;            ///< _pass differs from what the executor is drawing to.

    // Only used between a setter and the draw that follows it.
    Buffer* _vertexBuffer = nullptr;
    Buffer* _indexBuffer = nullptr;
    ProgramState* _programState = nullptr;
};

// end of _backend group
/// @}
CC_BACKEND_END
