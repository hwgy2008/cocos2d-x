/****************************************************************************
 Copyright (c) 2013-2016 Chukong Technologies Inc.
 Copyright (c) 2017-2018 Xiamen Yaji Software Co., Ltd.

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

#include <functional>
#include <memory>
#include <vector>
#include <stack>
#include <array>
#include <deque>

#include "platform/CCPlatformMacros.h"
#include "renderer/CCRenderCommand.h"
#include "renderer/CCTrianglesBatcher.h"
#include "renderer/backend/Types.h"

/**
 * @addtogroup renderer
 * @{
 */

NS_CC_BEGIN

using CullMode = backend::CullMode;
using Winding = backend::Winding;

namespace backend
{
    class Buffer;
    class CommandBuffer;
}

class Camera;
class EventListenerCustom;
class GLView;
class TrianglesCommand;
class MeshCommand;
class GroupCommand;
class CallbackCommand;
struct PipelineDescriptor;
class Texture2D;

/** Class that knows how to sort `RenderCommand` objects.
 Since the commands that have `z == 0` are "pushed back" in
 the correct order, the only `RenderCommand` objects that need to be sorted,
 are the ones that have `z < 0` and `z > 0`.
*/
class RenderQueue
{
public:
    /**
    RenderCommand will be divided into Queue Groups.
    */
    enum QUEUE_GROUP
    {
        /**Objects with globalZ smaller than 0.*/
        GLOBALZ_NEG = 0,
        /**Opaque 3D objects with 0 globalZ.*/
        OPAQUE_3D = 1,
        /**Transparent 3D objects with 0 globalZ.*/
        TRANSPARENT_3D = 2,
        /**2D objects with 0 globalZ.*/
        GLOBALZ_ZERO = 3,
        /**Objects with globalZ bigger than 0.*/
        GLOBALZ_POS = 4,
        QUEUE_COUNT = 5,
    };

public:
    /**Constructor.*/
    RenderQueue();
    /**Push a renderCommand into current renderqueue.*/
    void push_back(RenderCommand* command);
    /**Return the number of render commands.*/
    ssize_t size() const;
    /**Sort the render commands.*/
    void sort();
    /**Treat sorted commands as an array, access them one by one.*/
    RenderCommand* operator[](ssize_t index) const;
    /**Remove a command, wherever it is. While the queue is rendered it leaves a nullptr behind.*/
    bool remove(RenderCommand* command, bool isRendering);
    /**Clear all rendered commands.*/
    void clear();
    /**Whether it was used since the last clear(). Tells the renderer once which queues it has to look at.*/
    bool isUsed() const { return _isUsed; }
    void setUsed() { _isUsed = true; }
    /**Realloc command queues and reserve with given size. Note: this clears any existing commands.*/
    void realloc(size_t reserveSize);
    /**Get a sub group of the render queue.*/
    std::vector<RenderCommand*>& getSubQueue(QUEUE_GROUP group) { return _commands[group]; }
    /**Get the number of render commands contained in a subqueue.*/
    ssize_t getSubQueueSize(QUEUE_GROUP group) const { return _commands[group].size(); }
    
protected:
    /**The commands in the render queue.*/
    std::vector<RenderCommand*> _commands[QUEUE_COUNT];
    
    /**Cull state.*/
    bool _isCullEnabled;
    /**Depth test enable state.*/
    bool _isDepthEnabled;
    /**Depth buffer write state.*/
    bool _isDepthWrite;
    bool _isUsed = false;
};

class GroupCommandManager;


/** Which thread talks to the graphics API. */
enum class RenderThreadMode
{
    AUTO,            ///< A separate render thread if the device has more than one core and the GLView supports it.
    SINGLE_THREADED, ///< Everything on the main thread. Native graphics calls in CallbackCommand keep working.
    MULTI_THREADED,  ///< A separate render thread; falls back to the main thread, with a log message, if that is impossible.
};

/** The graphics API the engine draws with. */
enum class RenderBackend
{
    AUTO,   ///< What is proven best for the platform: Metal on Apple systems, OpenGL on all others.
    OPENGL, ///< OpenGL, or OpenGL ES on mobile devices.
    VULKAN, ///< Vulkan 1.1 on Windows and Android. OpenGL is used, with a log message, if that is impossible.
    METAL,
};

/* Class responsible for the rendering in.

Whenever possible prefer to use `TrianglesCommand` objects since the renderer will automatically batch them.
 */
class CC_DLL Renderer
{
public:
    
    /**The max number of vertices in a vertex buffer object.*/
    static const int VBO_SIZE = 65536;
    /**The max number of indices in a index buffer.*/
    static const int INDEX_VBO_SIZE = VBO_SIZE * 6 / 4;
    /**The rendercommands which can be batched will be saved into a list, this is the reserved size of this list.*/
    static const int BATCH_TRIAGCOMMAND_RESERVED_SIZE = 64;
    /**Reserved for material id, which means that the command could not be batched.*/
    static const int MATERIAL_ID_DO_NOT_BATCH = 0;
    /**Constructor.*/
    Renderer();
    /**Destructor.*/
    ~Renderer();

    //TODO: manage GLView inside Render itself
    void init();

    /**
     * Chooses the threading mode. Call it before the GLView is passed to Director::setOpenGLView, for example in
     * AppDelegate::initGLContextAttrs. The default is AUTO.
     * @return False when it is too late; the mode then stays unchanged.
     */
    static bool setRenderThreadMode(RenderThreadMode mode);
    /** Whether the mode asks for a render thread on this machine. It still runs without one if starting it fails. */
    static bool prefersRenderThread();
    /** The mode in effect: SINGLE_THREADED or MULTI_THREADED. */
    RenderThreadMode getActiveRenderThreadMode() const;

    /**
     * Chooses the graphics API. Call it before the GLView is created, for example in AppDelegate::initGLContextAttrs. The
     * default is AUTO. Vulkan needs shaders that were built with the game, see tools/ccshader/README.md, and does not
     * execute OpenGL calls of the game.
     * @return False when it is too late; the choice then stays unchanged.
     */
    static bool setRenderBackend(RenderBackend backend);
    static RenderBackend getPreferredRenderBackend();
    /** The API in use. Can differ from the preferred one after the GLView was created. */
    static RenderBackend getActiveRenderBackend();

    /**
     * How many finished frames may wait for the render thread: 1 overlaps both threads for the highest frame rate,
     * 0 gives the input latency of single threaded rendering. Takes effect with the next frame. The default is 1.
     * @return False for any other value.
     */
    bool setMaxFramesAhead(int frames);

    /**
     * Sets whether the system is told how long the main thread and the render thread work for every frame, and how long a
     * frame may take, see Director::setAnimationInterval(). It then chooses faster cores and clock rates when frames are
     * late, and may choose slower ones that need less power when there is time left. Disabled by default.
     * @return False if the system cannot do this, which changes nothing. Only Android 13 and newer can so far.
     */
    bool setPerformanceHintEnabled(bool enabled);
    bool isPerformanceHintEnabled() const;

    /** Moves rendering to its own thread if the mode asks for it and `view` allows it. Called by Director. */
    void startRenderThread(GLView* view);

    /**
     * For the platform code, after it told the game that the app goes to the background: keeps what only the graphics
     * context knows, answers those who wait for pixels, and frees memory that is not needed until the app comes back.
     */
    void prepareForBackground();
    /** For the platform code, before it tells the game that the app is back: restores everything if the context is gone. */
    void returnToForeground();
    /**
     * Restores everything if the graphics context was replaced, then dispatches EVENT_RENDERER_RECREATED. Called at the
     * beginning of every frame, and by platforms that learn about it at another time.
     */
    void recoverContext();

    /** Adds a `RenderComamnd` into the renderer */
    void addCommand(RenderCommand* command);

    /** Adds a `RenderComamnd` into the renderer specifying a particular render queue ID */
    void addCommand(RenderCommand* command, int renderQueueID);

    /** Pushes a group into the render queue */
    void pushGroup(int renderQueueID);

    /** Pops a group from the render queue */
    void popGroup();

    /** Creates a render queue and returns its Id */
    int createRenderQueue();

    /** Renders into the GLView all the queued `RenderCommand` objects */
    void render();

    /**
     * Renders what was recorded outside of a scene, for example into a RenderTexture in an update. It does not depend on
     * the scene, and until that is drawn the nodes can be changed, drawn once more or be gone. Does nothing while a scene
     * is visited or a group is open, because the order of commands matters there.
     */
    void renderIfOutsideOfScene();

    /** The global order of a command that is rendered before all others of its group, for example a clear. */
    static constexpr float FIRST_IN_GROUP = -3.0e38f;

    /**
     * Gives up memory with vertices or indices that queued commands may still point to. It is freed when they are rendered,
     * at once if there are none. For nodes that replace such memory after they were visited.
     * @js NA
     * @lua NA
     */
    static void releaseAfterRendering(std::shared_ptr<void> memory);
    static void freeAfterRendering(void* memory); ///< The same for memory of malloc().

    /** Cleans all `RenderCommand`s in the queue */
    void clean();

    /**
     * Sets whether consecutive sprites and texts are drawn with one draw call if they only differ in their texture. That costs the
     * GPU slightly more per pixel, so it is only done where it saves several calls at once. Enabled by default.
     */
    void setMultiTextureBatchingEnabled(bool enabled) { _trianglesBatcher.setMultiTextureBatchingEnabled(enabled); }
    bool isMultiTextureBatchingEnabled() const { return _trianglesBatcher.isMultiTextureBatchingEnabled(); }
    /**
     * Sets whether sprites and texts that stand still for some frames stay on the GPU instead of being transformed and uploaded
     * again in every frame. The picture is the same. Takes up to 8 MB. Enabled by default, except with Metal, where nobody has
     * tried it yet.
     */
    void setStillTrianglesKept(bool kept) { _trianglesBatcher.setStillTrianglesKept(kept); }
    bool areStillTrianglesKept() const { return _trianglesBatcher.areStillTrianglesKept(); }
    /** Whether text can be drawn together with sprites, see TrianglesCommand::setTextureContent(). */
    bool canBatchText() const { return _trianglesBatcher.canDrawText(); }

    /* returns the number of drawn batches in the last frame */
    ssize_t getDrawnBatches() const { return _drawnBatches; }
    /* RenderCommands (except) TrianglesCommand should update this value */
    void addDrawnBatches(ssize_t number) { _drawnBatches += number; };
    /* returns the number of drawn triangles in the last frame */
    ssize_t getDrawnVertices() const { return _drawnVertices; }
    /* RenderCommands (except) TrianglesCommand should update this value */
    void addDrawnVertices(ssize_t number) { _drawnVertices += number; };
    /* clear draw stats */
    void clearDrawStats() { _drawnBatches = _drawnVertices = 0; }

    /**
     Set render targets. If not set, will use default render targets. It will effect all commands.
     @flags Flags to indicate which attachment to be replaced.
     @colorAttachment The value to replace color attachment, only one color attachment supported now.
     @depthAttachment The value to repalce depth attachment.
     @stencilAttachment The value to replace stencil attachment. Depth attachment and stencil attachment
                        can be the same value.
     */
    void setRenderTarget(RenderTargetFlag flags, Texture2D* colorAttachment, Texture2D* depthAttachment, Texture2D* stencilAttachment);

    /**
     * Sets other render targets until popRenderTarget() brings back the current ones. The viewport and the clipping belong
     * to a render target: `viewport` is the one of the new targets, and nothing is clipped at first. Use both in callbacks
     * of render commands.
     */
    void pushRenderTarget(RenderTargetFlag flags, Texture2D* colorAttachment, Texture2D* depthAttachment, Texture2D* stencilAttachment, const Viewport& viewport);
    void popRenderTarget();
    /**
     * Gives the current render targets a stencil if they have none. Without it nothing can be clipped by a stencil in them,
     * and what should only change the stencil becomes visible. The stencil is empty and is there until the next change of the
     * render targets. Use in callbacks of render commands.
     */
    void requireStencil();
    /**
    Set clear values for each attachment.
    @flags Flags to indicate which attachment clear value to be modified.
    @color The clear color value.
    @depth The clear depth value.
    @stencil The clear stencil value.
    */
    void clear(ClearFlag flags, const Color4F& color, float depth, unsigned int stencil, float globalOrder);

    /**
     * Get color attachment.
     * @return Color attachment.
     */
    Texture2D* getColorAttachment() const;

    /**
     * Get depth attachment.
     * @return Depth attachment.
     */
    Texture2D* getDepthAttachment() const;

    /**
     * Get stencil attachment.
     * @return Stencil attachment.
     */
    Texture2D* getStencilAttachment() const;

    /**
     * Get color clear value.
     * @return Color clear value.
     */
    const Color4F& getClearColor() const;

    /**
     * Get depth clear value.
     * @return Depth clear value. 
     */
    float getClearDepth() const;

    /**
     * Get the index when the stencil buffer is cleared. 
     * @return The index used when the stencil buffer is cleared. 
     */
    unsigned int getClearStencil() const;

    /**
     * Get the clear flag.
     * @return The clear flag.
     */
    ClearFlag getClearFlag() const;

    /**
     * Get the render target flag.
     * @return The render target flag.
     */
    RenderTargetFlag getRenderTargetFlag() const;

    // depth/stencil state.

    /**
     * Enable/disable depth test. 
     * @param value true means enable depth test, otherwise false.
     */
    void setDepthTest(bool value);

    /**
     *  Enable/disable to update depth buffer. 
     * @param value true means enable writing into the depth buffer, otherwise false.
     */
    void setDepthWrite(bool value);

    /**
     * Set depth compare function.
     * @param func Specifies the value used for depth buffer comparisons.
     */
    void setDepthCompareFunction(backend::CompareFunction func);

    /**
     * Get whether depth test state is enabled or disabled.
     * @return true if depth test is enabled, otherwise false.
     */
    bool getDepthTest() const;

    /**
     * Get whether writing to depth buffer is enabled or not.
     * @return true if enable writing into the depth buffer, false otherwise.
     */
    bool getDepthWrite() const;

    /**
     * Get depth compare function.
     * @return Depth compare function.
     */
    backend::CompareFunction getDepthCompareFunction() const;

    /**
     * Enable/disable stencil test. 
     * @param value true means enable stencil test, otherwise false.
     */
    void setStencilTest(bool value);

    /**
     * Set front and back function and reference value for stencil testing.
     * @param func Specifies the stencil test function.
     * @param ref Specifies the reference value for the stencil test. 
     * @readMask Specifies a mask that is ANDed with both the reference value and the stored stencil value when the test is done. 
     */
    void setStencilCompareFunction(backend::CompareFunction func, unsigned int ref, unsigned int readMask);

    /**
     * Set front and back stencil test actions.
     * @param stencilFailureOp Specifies the action to take when the stencil test fails. 
     * @param depthFailureOp Specifies the stencil action when the stencil test passes, but the depth test fails. 
     * @param stencilDepthPassOp Specifies the stencil action when both the stencil test and the depth test pass, or when the stencil test passes and either there is no depth buffer or depth testing is not enabled. 
     */
    void setStencilOperation(backend::StencilOperation stencilFailureOp,
                             backend::StencilOperation depthFailureOp,
                             backend::StencilOperation stencilDepthPassOp);

    /**
     * Control the front and back writing of individual bits in the stencil planes.
     * @param mask Specifies a bit mask to enable and disable writing of individual bits in the stencil planes.
     */                
    void setStencilWriteMask(unsigned int mask);

    /**
     * Get whether stencil test is enabled or not.
     * @return true if stencil test is enabled, false otherwise.
     */
    bool getStencilTest() const;

    /// Get the action to take when the stencil test fails. 
    backend::StencilOperation getStencilFailureOperation() const;

    /// Get the stencil action when the stencil test passes, but the depth test fails. 
    backend::StencilOperation getStencilPassDepthFailureOperation() const;

    /// Get the stencil action when both the stencil test and the depth test pass, or when the stencil test passes and either there is no depth buffer or depth testing is not enabled. 
    backend::StencilOperation getStencilDepthPassOperation() const;

    /// Get the stencil test function.
    backend::CompareFunction getStencilCompareFunction() const;
    
    /**
     * Get the stencil readMask.
     * @return Stencil read mask.
     * @see `setStencilCompareFunction(backend::CompareFunction func, unsigned int ref, unsigned int readMask)`
     */ 
    unsigned int getStencilReadMask() const;

    /**
     * Get the stencil write mask.
     * @return Stencil write mask.
     * @see `setStencilWriteMask(unsigned int mask)`
     */
    unsigned int getStencilWriteMask() const; 
    
    /**
     * Get stencil reference value set by `setStencilCompareFunction`. 
     * @return Stencil reference value.
     * @see `setStencilCompareFunction(backend::CompareFunction func, unsigned int ref, unsigned int readMask)`
     */
    unsigned int getStencilReferenceValue() const;

    /**
     * Fixed-function state
     * @param mode Controls if primitives are culled when front facing, back facing, or not culled at all.
     */
    void setCullMode(CullMode mode) { _cullMode = mode; }

    /**
     * Get cull mode.
     * @return The cull mode.
     */
    CullMode getCullMode() const { return _cullMode; }

    /**
     * Fixed-function state
     * @param winding The winding order of front-facing primitives.
     */
    void setWinding(Winding winding) { _winding = winding; }

    /**
     * Get winding mode.
     * @return The winding mode.
     */
    Winding getWinding() const { return _winding; }

    /**
     * Fixed-function state
     * @param x The x coordinate of the upper-left corner of the viewport.
     * @param y The y coordinate of the upper-left corner of the viewport.
     * @param w The width of the viewport, in pixels.
     * @param h The height of the viewport, in pixels.
     */
    void setViewPort(int x, int y, unsigned int w, unsigned int h);

    /// Get viewport.
    const Viewport& getViewport() const { return _viewport; }

    /**
     * Enable/disable scissor test. 
     * @param enabled true if enable scissor test, false otherwise.
     */
    void setScissorTest(bool enabled);

    /**
     * Fixed-function state
     * @param x, y Specifies the lower left corner of the scissor box
     * @param wdith Specifies the width of the scissor box
     * @param height Specifies the height of the scissor box
     */
    void setScissorRect(float x, float y, float width, float height);
    bool getScissorTest() const; ///< Get whether scissor test is enabled or not.
    const ScissorRect& getScissorRect() const; ///< Get scissor rectangle.

    /**
     * Gets a number that stands for what checkVisibility() compares with while nodes are visited, 0 at other times.
     * The result for a node that did not move is the same as long as it is.
     */
    uint32_t getCullingId() const { return _culling.camera ? _cullingId : 0; }

    /**
     * Same as checkVisibility(), but only asks again when the answer can have changed.
     * @param isVisible What was returned for the node the last time.
     * @param cullingId Kept by the node, 0 at first.
     * @param isTransformUpdated Whether `transform` or `size` changed since then.
     */
    bool updateVisibility(bool isVisible, uint32_t& cullingId, const Mat4& transform, const Size& size, bool isTransformUpdated);

    /** returns whether or not a rectangle is visible or not */
    bool checkVisibility(const Mat4& transform, const Size& size);
    
protected:
    friend class Director;
    friend class Scene;

    /// What checkVisibility() compares nodes with.
    struct Culling
    {
        const Camera* camera = nullptr;
        Mat4 viewProjection;
        Rect visibleRect;
        Size winSize;
    };
    void prepareCulling(const Camera* camera, Culling& culling) const;
    /// Nodes are visited until endVisit(). All of them can use what is determined about the camera here, which is nullptr if there is none.
    void beginVisit(const Camera* camera);
    void endVisit();
    bool _isVisiting = false;
    Culling _culling;
    uint32_t _cullingId = 0;
    friend class GroupCommand;
    friend class RenderCommand;
    friend class StencilStateManager;

    /// Changes whenever the queues are emptied. A command with this serial is in one of them.
    static uint32_t s_queueSerial;
    static Renderer* s_renderer;
    static void removeCommand(RenderCommand* command);
    static void removeGroup(GroupCommand* command);
    /// A queued command does not own its program state, and its node can be given another one before it is rendered.
    static void keepUntilRendered(backend::ProgramState* programState);
    std::vector<backend::ProgramState*> _keptProgramStates;
    std::vector<std::shared_ptr<void>> _releasedMemory;
    bool _hasCommands = false;

    inline GroupCommandManager * getGroupCommandManager() const { return _groupCommandManager; }
    void drawBatchedTriangles();
    void drawCustomCommand(RenderCommand* command);
    void drawMeshCommand(RenderCommand* command);
    void captureScreen(RenderCommand* command);

    /// Runs user code between draws.
    void runCallback(const RenderCommand* command, const std::function<void()>& callback);

    void beginFrame(); /// Indicate the begining of a frame
    void endFrame(); /// Finish a frame. Also shows it if the view has a SurfaceHost.

    ///Draw the previews queued triangles and flush previous context
    void flush();
    
    void flush2D();
    
    void flush3D();

    void flushTriangles();

    void processRenderCommand(RenderCommand* command);
    void processGroupCommand(GroupCommand*);
    void visitRenderQueue(RenderQueue& queue);
    void doVisitRenderQueue(const std::vector<RenderCommand*>&);

    void beginRenderPass(RenderCommand*); /// Begin a render pass.
    
    void pushStateBlock();

    void popStateBlock();

    Viewport _viewport;
    CullMode _cullMode  = CullMode::NONE;
    Winding _winding    = Winding::COUNTER_CLOCK_WISE; //default front face is CCW in GL

    std::stack<int> _commandGroupStack;
    
    std::vector<RenderQueue> _renderGroups;
    std::vector<int> _usedRenderGroups; ///< Those with commands. There are as many groups as were ever needed at once.

    TrianglesBatcher _trianglesBatcher;

    struct ClearCommand;
    std::vector<std::unique_ptr<ClearCommand>> _clearCommands;
    size_t _usedClearCommands = 0;

    backend::CommandBuffer* _commandBuffer = nullptr;
    backend::RenderPassDescriptor _renderPassDescriptor;
    backend::DepthStencilDescriptor _depthStencilDescriptor;

    int _framesUntilCopiesExpire = 0; ///< Of the render targets saved by prepareForBackground().

    // stats
    unsigned int _drawnBatches = 0;
    unsigned int _drawnVertices = 0;
    //the flag for checking whether renderer is rendering
    bool _isRendering = false;
    bool _isDepthTestFor2D = false;
        
    GroupCommandManager* _groupCommandManager = nullptr;

    unsigned int _stencilRef = 0;

    // weak reference
    Texture2D* _colorAttachment = nullptr;
    Texture2D* _depthAttachment = nullptr;
    Texture2D* _stencilAttachment = nullptr;
    Color4F _clearColor = Color4F::BLACK;
    ClearFlag _clearFlag;
    RenderTargetFlag _renderTargetFlag = RenderTargetFlag::COLOR;

    struct ScissorState
    {
        ScissorRect rect;
        bool isEnabled = false;
    };
    ScissorState _scissorState;
    
    struct StateBlock{
        bool depthTest = false;
        bool depthWrite = false;
        backend::CullMode  cullMode = backend::CullMode::NONE;
    };

    std::deque<StateBlock> _stateBlockStack;

    struct RenderTargetState
    {
        RenderTargetFlag flags;
        Texture2D* colorAttachment;
        Texture2D* depthAttachment;
        Texture2D* stencilAttachment;
        Viewport viewport;
        ScissorState scissorState;
        backend::DepthStencilDescriptor depthStencil;
        unsigned int stencilRef;
        int stencilLayer;
    };
    std::vector<RenderTargetState> _renderTargetStack;
    int _stencilLayer = -1; ///< The one StencilStateManager uses. They are counted in every render target anew.

    struct SpareStencil;
    std::vector<SpareStencil> _spareStencils; ///< Lent to render targets that have none of their own.
};

NS_CC_END

/**
 end of support group
 @}
 */
