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

#include "renderer/CCRenderCommand.h"
#include "renderer/backend/NativeRenderContext.h"

#include <functional>
#include <memory>
#include <vector>

/**
 * @addtogroup renderer
 * @{
 */

NS_CC_BEGIN

namespace backend
{
    class Buffer;
    class TextureBackend;
}

/**
Callback command is used to invoke a callback function when this command is
executed. You can do some logic opertion in the callback, such as invoking
renderer to set depth/stencil test. Don't suggest to invoke backen API in
the callback function.
*/
class CC_DLL CallbackCommand : public RenderCommand
{
public:
    CallbackCommand();

    void init(float globalZOrder);
    void init(float globalZorder, const Mat4 &transform, unsigned int);

    /**
     Execute the render command and call callback functions.
     */
    void execute();
    /**Callback function.*/
    std::function<void()> func;
};

/**
 * CaptureScreenCallbackCommand is used to capture the screen.
 */
class CC_DLL CaptureScreenCallbackCommand : public RenderCommand
{
public:
    CaptureScreenCallbackCommand();
    
    void init(float globalZOrder);
    
    /**
     * A callback function to do with the image after capture from the color buffer.
     */
    std::function<void(const unsigned char*, int, int)> func;
    /** The same for a callback that keeps the pixels instead of copying them. `func` is not called if this is set. */
    std::function<void(const std::shared_ptr<void>&, int, int)> sharedFunc;
};

/**
 * Runs code that calls OpenGL or Metal directly, in order with the surrounding draws.
 *
 * The code runs on the render thread: capture values, not `this`, and do not touch nodes, Director or anything else
 * the main thread uses. It may change any graphics state; the engine restores what it needs afterwards.
 */
class CC_DLL NativeRenderCommand : public RenderCommand
{
public:
    using Function = std::function<void(const backend::NativeRenderContext&)>;

    NativeRenderCommand();

    /**
     * @param globalZOrder The global order of command, used for rendercommand sorting.
     * @param textures, buffers Objects the code uses, in the order NativeRenderContext numbers them. The engine keeps
     *                          them alive until the code has run.
     * @param execute Called once for every time the command is added to the renderer.
     */
    void init(float globalZOrder, const std::vector<backend::TextureBackend*>& textures, const std::vector<backend::Buffer*>& buffers, const Function& execute);

    const std::vector<backend::TextureBackend*>& getTextures() const { return _textures; }
    const std::vector<backend::Buffer*>& getBuffers() const { return _buffers; }
    const Function& getFunction() const { return _execute; }

private:
    std::vector<backend::TextureBackend*> _textures; // weak: the renderer retains them when the command is recorded
    std::vector<backend::Buffer*> _buffers;
    Function _execute;
};

NS_CC_END
/**
 end of support group
 @}
 */
