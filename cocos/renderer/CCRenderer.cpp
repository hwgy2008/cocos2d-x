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
#include "renderer/CCRenderer.h"

#include "base/CCRefPtr.h"

#include <algorithm>

#include "renderer/CCTrianglesCommand.h"
#include "renderer/CCCustomCommand.h"
#include "renderer/CCCallbackCommand.h"
#include "renderer/CCGroupCommand.h"
#include "renderer/CCMeshCommand.h"
#include "renderer/CCMaterial.h"
#include "renderer/CCTechnique.h"
#include "renderer/CCPass.h"
#include "renderer/CCTexture2D.h"
#include "renderer/CCTextureCache.h"
#include "renderer/ccShaders.h"

#include "base/CCConfiguration.h"
#include "base/CCDirector.h"
#include "base/CCEventCustom.h"
#include "base/CCEventDispatcher.h"
#include "base/CCEventListenerCustom.h"
#include "base/CCEventType.h"
#include "2d/CCCamera.h"
#include "2d/CCScene.h"
#include "math/MathUtil.h"
#include "xxhash.h"

#include "renderer/backend/Backend.h"
#include "renderer/backend/SurfaceHost.h"
#ifdef CC_USE_VULKAN
#include "renderer/backend/vulkan/VKContext.h"
#endif
#include "renderer/backend/thread/FrameScheduler.h"
#include "platform/CCGLView.h"

NS_CC_BEGIN

// helper
static bool compareRenderCommand(RenderCommand* a, RenderCommand* b)
{
    return a->getGlobalOrder() < b->getGlobalOrder();
}

static bool compare3DCommand(RenderCommand* a, RenderCommand* b)
{
    return  a->getDepth() > b->getDepth();
}

// queue
RenderQueue::RenderQueue()
{
}

void RenderQueue::push_back(RenderCommand* command)
{
    float z = command->getGlobalOrder();
    if(z < 0)
    {
        _commands[QUEUE_GROUP::GLOBALZ_NEG].push_back(command);
    }
    else if(z > 0)
    {
        _commands[QUEUE_GROUP::GLOBALZ_POS].push_back(command);
    }
    else
    {
        if(command->is3D())
        {
            if(command->isTransparent())
            {
                _commands[QUEUE_GROUP::TRANSPARENT_3D].push_back(command);
            }
            else
            {
                _commands[QUEUE_GROUP::OPAQUE_3D].push_back(command);
            }
        }
        else
        {
            _commands[QUEUE_GROUP::GLOBALZ_ZERO].push_back(command);
        }
    }
}

ssize_t RenderQueue::size() const
{
    ssize_t result(0);
    for(int index = 0; index < QUEUE_GROUP::QUEUE_COUNT; ++index)
    {
        result += _commands[index].size();
    }
    
    return result;
}

void RenderQueue::sort()
{
    // Don't sort _queue0, it already comes sorted
    std::stable_sort(std::begin(_commands[QUEUE_GROUP::TRANSPARENT_3D]), std::end(_commands[QUEUE_GROUP::TRANSPARENT_3D]), compare3DCommand);
    std::stable_sort(std::begin(_commands[QUEUE_GROUP::GLOBALZ_NEG]), std::end(_commands[QUEUE_GROUP::GLOBALZ_NEG]), compareRenderCommand);
    std::stable_sort(std::begin(_commands[QUEUE_GROUP::GLOBALZ_POS]), std::end(_commands[QUEUE_GROUP::GLOBALZ_POS]), compareRenderCommand);
}

RenderCommand* RenderQueue::operator[](ssize_t index) const
{
    for(int queIndex = 0; queIndex < QUEUE_GROUP::QUEUE_COUNT; ++queIndex)
    {
        if(index < static_cast<ssize_t>(_commands[queIndex].size()))
            return _commands[queIndex][index];
        else
        {
            index -= _commands[queIndex].size();
        }
    }
    
    CCASSERT(false, "invalid index");
    return nullptr;
}

bool RenderQueue::remove(RenderCommand* command, bool isRendering)
{
    for (auto& commands : _commands)
    {
        auto iter = std::find(commands.begin(), commands.end(), command);
        if (iter == commands.end())
            continue;
        if (isRendering)
            *iter = nullptr;
        else
            commands.erase(iter);
        return true;
    }
    return false;
}

void RenderQueue::clear()
{
    for(int i = 0; i < QUEUE_GROUP::QUEUE_COUNT; ++i)
    {
        _commands[i].clear();
    }
    _isUsed = false;
}

void RenderQueue::realloc(size_t reserveSize)
{
    for(int i = 0; i < QUEUE_GROUP::QUEUE_COUNT; ++i)
    {
        _commands[i] = std::vector<RenderCommand*>();
        _commands[i].reserve(reserveSize);
    }
}

//
//
//
static const int DEFAULT_RENDER_QUEUE = 0;

//
// constructors, destructor, init
//
struct Renderer::ClearCommand : public CallbackCommand
{
    ClearFlag flags;
    Color4F color;
    float depth;
    unsigned int stencil;
};

struct Renderer::SpareStencil
{
    RefPtr<Texture2D> texture;
    int unusedFrames;
};

uint32_t Renderer::s_queueSerial = 1;
Renderer* Renderer::s_renderer = nullptr;

Renderer::Renderer()
{
    s_renderer = this;
    _groupCommandManager = new (std::nothrow) GroupCommandManager();
    
    _commandGroupStack.push(DEFAULT_RENDER_QUEUE);
    
    RenderQueue defaultRenderQueue;
    _renderGroups.push_back(defaultRenderQueue);
}

Renderer::~Renderer()
{
    clean();
    s_renderer = nullptr;
    _renderGroups.clear();
    _groupCommandManager->release();
    
    CC_SAFE_RELEASE(_commandBuffer);
}

void Renderer::init()
{
    CC_SAFE_RELEASE(_commandBuffer);
    _trianglesBatcher.init();
    _commandBuffer = backend::Device::getInstance()->newCommandBuffer();
}

namespace {
RenderThreadMode s_renderThreadMode = RenderThreadMode::AUTO;
bool s_renderThreadModeFixed = false;
RenderBackend s_renderBackend = RenderBackend::AUTO;
}

bool Renderer::setRenderThreadMode(RenderThreadMode mode)
{
    if (s_renderThreadModeFixed)
    {
        CCLOG("cocos2d: the render thread mode cannot change after Director::setOpenGLView");
        return false;
    }
    s_renderThreadMode = mode;
    return true;
}

bool Renderer::prefersRenderThread()
{
    if (s_renderThreadMode == RenderThreadMode::AUTO)
        return std::thread::hardware_concurrency() > 1;
    return s_renderThreadMode == RenderThreadMode::MULTI_THREADED;
}

bool Renderer::setRenderBackend(RenderBackend backend)
{
    if (backend::Device::getExistingInstance())
    {
        CCLOG("cocos2d: the graphics API cannot change after the GLView was created");
        return false;
    }
    s_renderBackend = backend;
    return true;
}

RenderBackend Renderer::getPreferredRenderBackend()
{
    return s_renderBackend;
}

RenderBackend Renderer::getActiveRenderBackend()
{
#if defined(CC_USE_METAL)
    return RenderBackend::METAL;
#elif defined(CC_USE_VULKAN)
    return backend::VKContext::active() ? RenderBackend::VULKAN : RenderBackend::OPENGL;
#else
    return RenderBackend::OPENGL;
#endif
}

RenderThreadMode Renderer::getActiveRenderThreadMode() const
{
    return backend::Device::getInstance()->scheduler().isThreaded() ? RenderThreadMode::MULTI_THREADED : RenderThreadMode::SINGLE_THREADED;
}

bool Renderer::setMaxFramesAhead(int frames)
{
    return backend::Device::getInstance()->scheduler().setMaxFramesAhead(frames);
}

bool Renderer::setPerformanceHintEnabled(bool enabled)
{
    return backend::Device::getInstance()->scheduler().performanceHint().setEnabled(enabled);
}

bool Renderer::isPerformanceHintEnabled() const
{
    return backend::Device::getInstance()->scheduler().performanceHint().isEnabled();
}

void Renderer::startRenderThread(GLView* view)
{
    s_renderThreadModeFixed = true;
    auto& scheduler = backend::Device::getInstance()->scheduler();
    if (scheduler.isThreaded()) return;
    auto surface = view->getSurfaceHost();
    scheduler.setSurface(surface); // Frames are shown through it in both modes.
    if (!prefersRenderThread()) return;
    if (!surface)
    {
        CCLOG("cocos2d: rendering stays on the main thread: this GLView does not provide a SurfaceHost");
        return;
    }
    scheduler.startThread();
}

void Renderer::addCommand(RenderCommand* command)
{
    int renderQueueID =_commandGroupStack.top();
    addCommand(command, renderQueueID);
}

void Renderer::addCommand(RenderCommand* command, int renderQueueID)
{
    CCASSERT(!_isRendering, "Cannot add command while rendering");
    CCASSERT(renderQueueID >=0, "Invalid render queue");
    CCASSERT(command->getType() != RenderCommand::Type::UNKNOWN_COMMAND, "Invalid Command Type");

    _hasCommands = true;
    auto& group = _renderGroups[renderQueueID];
    if (!group.isUsed())
    {
        group.setUsed();
        _usedRenderGroups.push_back(renderQueueID);
    }
    group.push_back(command);
    command->_queueSerial.value = s_queueSerial;
    if (auto programState = command->getPipelineDescriptor().programState)
        keepUntilRendered(programState);
}

void Renderer::removeCommand(RenderCommand* command)
{
    // A node that is visited twice is in there twice.
    if (s_renderer)
        for (int group : s_renderer->_usedRenderGroups)
            while (s_renderer->_renderGroups[group].remove(command, s_renderer->_isRendering))
                ;
}

void Renderer::removeGroup(GroupCommand* command)
{
    removeCommand(command);
    // While it is rendered, nothing can be added to a queue, and all of them are emptied afterwards.
    if (s_renderer && !s_renderer->_isRendering)
        s_renderer->_renderGroups[command->getRenderQueueID()].clear();
}

void Renderer::keepUntilRendered(backend::ProgramState* programState)
{
    if (programState->_queueSerial == s_queueSerial || !s_renderer)
        return;
    programState->_queueSerial = s_queueSerial;
    programState->retain();
    s_renderer->_keptProgramStates.push_back(programState);
}

void Renderer::releaseAfterRendering(std::shared_ptr<void> memory)
{
    if (memory && s_renderer && s_renderer->_hasCommands)
        s_renderer->_releasedMemory.push_back(std::move(memory));
}

void Renderer::freeAfterRendering(void* memory)
{
    if (memory)
        releaseAfterRendering(std::shared_ptr<void>(memory, free));
}

void Renderer::pushGroup(int renderQueueID)
{
    CCASSERT(!_isRendering, "Cannot change render queue while rendering");
    _commandGroupStack.push(renderQueueID);
}

void Renderer::popGroup()
{
    CCASSERT(!_isRendering, "Cannot change render queue while rendering");
    _commandGroupStack.pop();
}

int Renderer::createRenderQueue()
{
    RenderQueue newRenderQueue;
    _renderGroups.push_back(newRenderQueue);
    return (int)_renderGroups.size() - 1;
}

void Renderer::processGroupCommand(GroupCommand* command)
{
    flush();

    int renderQueueID = ((GroupCommand*) command)->getRenderQueueID();

    if (command->_onBegin)
        command->_onBegin();
    pushStateBlock();
    //apply default state for all render queues
    setDepthTest(false);
    setDepthWrite(false);
    setCullMode(backend::CullMode::NONE);
    visitRenderQueue(_renderGroups[renderQueueID]);
    popStateBlock();
    if (command->_onEnd)
        command->_onEnd();
}

void Renderer::processRenderCommand(RenderCommand* command)
{
    auto commandType = command->getType();
    switch(commandType)
    {
        case RenderCommand::Type::TRIANGLES_COMMAND:
        {
            // flush other queues
            flush3D();
            
            auto cmd = static_cast<TrianglesCommand*>(command);
            
            // flush own queue when buffer is full
            if (!_trianglesBatcher.hasSpace(*cmd))
            {
                CCASSERT(cmd->getVertexCount() < VBO_SIZE, "VBO for vertex is not big enough, please break the data down or use customized render command");
                CCASSERT(cmd->getIndexCount() < INDEX_VBO_SIZE, "VBO for index is not big enough, please break the data down or use customized render command");
                drawBatchedTriangles();
            }
            
            // queue it
            _trianglesBatcher.queue(cmd);
        }
            break;
        case RenderCommand::Type::MESH_COMMAND:
            flush2D();
            drawMeshCommand(command);
            break;
        case RenderCommand::Type::GROUP_COMMAND:
            processGroupCommand(static_cast<GroupCommand*>(command));
            break;
        case RenderCommand::Type::CUSTOM_COMMAND:
            flush();
            drawCustomCommand(command);
            break;
        case RenderCommand::Type::CALLBACK_COMMAND:
            flush();
            runCallback(command, [command] { static_cast<CallbackCommand*>(command)->execute(); });
            break;
        case RenderCommand::Type::NATIVE_COMMAND:
        {
            flush();
            auto native = static_cast<NativeRenderCommand*>(command);
            beginRenderPass(command);
            _commandBuffer->callNative(native->getTextures(), native->getBuffers(), native->getFunction());
            break;
        }
        case RenderCommand::Type::CAPTURE_SCREEN_COMMAND:
            flush();
            captureScreen(command);
            break;
        default:
            assert(false);
            break;
    }
}

void Renderer::captureScreen(RenderCommand *command)
{
    // The whole window, whatever part of it or which texture was drawn to last.
    auto view = Director::getInstance()->getOpenGLView();
    auto size = view->getFrameSize();
#if (CC_TARGET_PLATFORM == CC_PLATFORM_MAC) || (CC_TARGET_PLATFORM == CC_PLATFORM_WIN32) || (CC_TARGET_PLATFORM == CC_PLATFORM_LINUX)
    size = size * view->getFrameZoomFactor() * view->getRetinaFactor();
#endif
    auto captureCommand = static_cast<CaptureScreenCallbackCommand*>(command);
    auto callback = captureCommand->sharedFunc;
    if (!callback && captureCommand->func)
        callback = [func = captureCommand->func](const std::shared_ptr<void>& pixels, int width, int height) {
            func(static_cast<const unsigned char*>(pixels.get()), width, height);
        };
    _commandBuffer->captureScreen(std::move(callback), static_cast<uint32_t>(size.width), static_cast<uint32_t>(size.height));
}

void Renderer::visitRenderQueue(RenderQueue& queue)
{
    //
    //Process Global-Z < 0 Objects
    //
    doVisitRenderQueue(queue.getSubQueue(RenderQueue::QUEUE_GROUP::GLOBALZ_NEG));

    //
    //Process Opaque Object
    //
    pushStateBlock();
    setDepthTest(true); //enable depth test in 3D queue by default
    setDepthWrite(true);
    setCullMode(backend::CullMode::BACK);
    doVisitRenderQueue(queue.getSubQueue(RenderQueue::QUEUE_GROUP::OPAQUE_3D));
    
    //
    //Process 3D Transparent object
    //
    setDepthWrite(false);
    doVisitRenderQueue(queue.getSubQueue(RenderQueue::QUEUE_GROUP::TRANSPARENT_3D));
    popStateBlock();

    //
    //Process Global-Z = 0 Queue
    //
    doVisitRenderQueue(queue.getSubQueue(RenderQueue::QUEUE_GROUP::GLOBALZ_ZERO));
        
    //
    //Process Global-Z > 0 Queue
    //
    doVisitRenderQueue(queue.getSubQueue(RenderQueue::QUEUE_GROUP::GLOBALZ_POS));

}

void Renderer::doVisitRenderQueue(const std::vector<RenderCommand*>& renderCommands)
{
    for (const auto& command : renderCommands)
    {
        // A callback before it can have destroyed the command.
        if (command)
            processRenderCommand(command);
    }
    flush();
}

void Renderer::render()
{
    //TODO: setup camera or MVP
    _isRendering = true;
//    if (_glViewAssigned)
    {
        //Process render commands
        //1. Sort render commands based on ID
        for (int group : _usedRenderGroups)
        {
            _renderGroups[group].sort();
        }
        visitRenderQueue(_renderGroups[0]);
    }
    clean();
    _isRendering = false;
    // Without a render thread the draws happen here, as code around render() may expect.
    backend::Device::getInstance()->scheduler().flushIfInline();
}

void Renderer::renderIfOutsideOfScene()
{
    if (!_isVisiting && !_isRendering && _commandGroupStack.size() == 1)
        render();
}

void Renderer::runCallback(const RenderCommand* command, const std::function<void()>& callback)
{
    if (!command->hasNativeCallbacks())
    {
        callback();
        return;
    }
    backend::Device::getInstance()->scheduler().runNativeCallback(callback);
}

void Renderer::beginFrame()
{
    _commandBuffer->beginFrame();
    _trianglesBatcher.beginFrame();
    backend::Device::getInstance()->destroyPending();
    recoverContext();
#if CC_ENABLE_CACHE_TEXTURE_DATA
    // Something was shown since the app came back, so the graphics context is still there.
    if (_framesUntilCopiesExpire > 0 && --_framesUntilCopiesExpire == 0)
        VolatileTextureMgr::releaseSavedRenderTargets();
#endif
}

void Renderer::recoverContext()
{
#if CC_ENABLE_CACHE_TEXTURE_DATA
    auto device = backend::Device::getInstance();
    if (!device->scheduler().takeContextLoss())
        return;
    CCLOG("cocos2d: the graphics context was lost, everything is loaded again");
    // From the bottom to the top: the objects themselves, the content that is known, and what only the game knows.
    device->restoreResources();
    VolatileTextureMgr::reloadAllTextures();
    EventCustom event(EVENT_RENDERER_RECREATED);
    Director::getInstance()->getEventDispatcher()->dispatchEvent(&event);
#endif
}

void Renderer::prepareForBackground()
{
#if CC_ENABLE_CACHE_TEXTURE_DATA
    _framesUntilCopiesExpire = 0;
    VolatileTextureMgr::saveRenderTargets();
#endif
    _trianglesBatcher.releaseKept();
    auto& scheduler = backend::Device::getInstance()->scheduler();
    scheduler.finishReadbacks();
    scheduler.trimMemory();
}

void Renderer::returnToForeground()
{
    backend::Device::getInstance()->scheduler().checkContext();
    recoverContext();
    _framesUntilCopiesExpire = 3; // The render thread has finished the first one then.
}

void Renderer::endFrame()
{
    static const int MAX_UNUSED_FRAMES = 60;
    _spareStencils.erase(std::remove_if(_spareStencils.begin(), _spareStencils.end(), [](SpareStencil& stencil) { return ++stencil.unusedFrames > MAX_UNUSED_FRAMES; }), _spareStencils.end());
    _commandBuffer->endFrame();
    backend::Device::getInstance()->scheduler().performanceHint().reportFrame(Director::getInstance()->getAnimationInterval());
}

void Renderer::clean()
{
    // Clear render group
    for (int j : _usedRenderGroups)
    {
        //commands are owned by nodes
        // for (const auto &cmd : _renderGroups[j])
        // {
        //     cmd->releaseToCommandPool();
        // }
        _renderGroups[j].clear();
    }
    _usedRenderGroups.clear();
    if (++s_queueSerial == 0)
        ++s_queueSerial;
    // Releasing the last reference can destroy a texture and with it more of them.
    auto kept = std::move(_keptProgramStates);
    _keptProgramStates.clear();
    for (auto programState : kept)
        programState->release();
    kept.clear();
    if (_keptProgramStates.empty())
        _keptProgramStates = std::move(kept);

    // Clear batch commands
    _trianglesBatcher.clear();
    _hasCommands = false;
    _releasedMemory.clear();
    _usedClearCommands = 0;
}

void Renderer::setDepthTest(bool value)
{
    _depthStencilDescriptor.depthTestEnabled = value;
}

void Renderer::setDepthWrite(bool value)
{
    _depthStencilDescriptor.depthWriteEnabled = value;
}

void Renderer::setDepthCompareFunction(backend::CompareFunction func)
{
    _depthStencilDescriptor.depthCompareFunction = func;
}

backend::CompareFunction Renderer::getDepthCompareFunction() const
{
    return _depthStencilDescriptor.depthCompareFunction;
}

bool Renderer::Renderer::getDepthTest() const
{
    return _depthStencilDescriptor.depthTestEnabled;
}

bool Renderer::getDepthWrite() const
{
    return _depthStencilDescriptor.depthWriteEnabled;
}

void Renderer::setStencilTest(bool value)
{
    _depthStencilDescriptor.stencilTestEnabled = value;
}

void Renderer::setStencilCompareFunction(backend::CompareFunction func, unsigned int ref, unsigned int readMask)
{
    _depthStencilDescriptor.frontFaceStencil.stencilCompareFunction = func;
    _depthStencilDescriptor.backFaceStencil.stencilCompareFunction = func;

    _depthStencilDescriptor.frontFaceStencil.readMask = readMask;
    _depthStencilDescriptor.backFaceStencil.readMask = readMask;

    _stencilRef = ref;
}

void Renderer::setStencilOperation(backend::StencilOperation stencilFailureOp,
                             backend::StencilOperation depthFailureOp,
                             backend::StencilOperation stencilDepthPassOp)
{
    _depthStencilDescriptor.frontFaceStencil.stencilFailureOperation = stencilFailureOp;
    _depthStencilDescriptor.backFaceStencil.stencilFailureOperation = stencilFailureOp;

    _depthStencilDescriptor.frontFaceStencil.depthFailureOperation = depthFailureOp;
    _depthStencilDescriptor.backFaceStencil.depthFailureOperation = depthFailureOp;

    _depthStencilDescriptor.frontFaceStencil.depthStencilPassOperation = stencilDepthPassOp;
    _depthStencilDescriptor.backFaceStencil.depthStencilPassOperation = stencilDepthPassOp;
}

void Renderer::setStencilWriteMask(unsigned int mask)
{
    _depthStencilDescriptor.frontFaceStencil.writeMask = mask;
    _depthStencilDescriptor.backFaceStencil.writeMask = mask;
}

bool Renderer::getStencilTest() const
{
    return _depthStencilDescriptor.stencilTestEnabled;
}

backend::StencilOperation Renderer::getStencilFailureOperation() const
{
    return _depthStencilDescriptor.frontFaceStencil.stencilFailureOperation;
}

backend::StencilOperation Renderer::getStencilPassDepthFailureOperation() const
{
    return _depthStencilDescriptor.frontFaceStencil.depthFailureOperation;
}

backend::StencilOperation Renderer::getStencilDepthPassOperation() const
{
    return _depthStencilDescriptor.frontFaceStencil.depthStencilPassOperation;
}

backend::CompareFunction Renderer::getStencilCompareFunction() const
{
    return _depthStencilDescriptor.frontFaceStencil.stencilCompareFunction;
}

unsigned int Renderer::getStencilReadMask() const
{
    return _depthStencilDescriptor.frontFaceStencil.readMask;
}

unsigned int Renderer::getStencilWriteMask() const
{
    return _depthStencilDescriptor.frontFaceStencil.writeMask;
}

unsigned int Renderer::getStencilReferenceValue() const
{
    return _stencilRef;
}

void Renderer::setViewPort(int x, int y, unsigned int w, unsigned int h)
{
    _viewport.x = x;
    _viewport.y = y;
    _viewport.w = w;
    _viewport.h = h;
}

void Renderer::drawBatchedTriangles()
{
    auto command = _trianglesBatcher.prepare(_colorAttachment != nullptr);
    if (!command)
        return;
    beginRenderPass(command);
    _drawnVertices += _trianglesBatcher.getIndexCount();
    _drawnBatches += _trianglesBatcher.draw(*_commandBuffer);
    _commandBuffer->endRenderPass();
}

void Renderer::drawCustomCommand(RenderCommand *command)
{
    auto cmd = static_cast<CustomCommand*>(command);

    if (cmd->getBeforeCallback()) runCallback(cmd, cmd->getBeforeCallback());

    beginRenderPass(command);
    _commandBuffer->setVertexBuffer(cmd->getVertexBuffer());
    _commandBuffer->setProgramState(cmd->getPipelineDescriptor().programState);
    
    auto drawType = cmd->getDrawType();
    _commandBuffer->setLineWidth(cmd->getLineWidth());
    if (CustomCommand::DrawType::ELEMENT == drawType)
    {
        _commandBuffer->setIndexBuffer(cmd->getIndexBuffer());
        _commandBuffer->drawElements(cmd->getPrimitiveType(),
                                     cmd->getIndexFormat(),
                                     cmd->getIndexDrawCount(),
                                     cmd->getIndexDrawOffset());
        _drawnVertices += cmd->getIndexDrawCount();
    }
    else
    {
        _commandBuffer->drawArrays(cmd->getPrimitiveType(),
                                   cmd->getVertexDrawStart(),
                                   cmd->getVertexDrawCount());
        _drawnVertices += cmd->getVertexDrawCount();
    }
    _drawnBatches++;
    _commandBuffer->endRenderPass();

    if (cmd->getAfterCallback()) runCallback(cmd, cmd->getAfterCallback());
}

void Renderer::drawMeshCommand(RenderCommand *command)
{
    //MeshCommand and CustomCommand are identical while rendering.
    drawCustomCommand(command);
}


void Renderer::flush()
{
    flush2D();
    flush3D();
}

void Renderer::flush2D()
{
    flushTriangles();
}

void Renderer::flush3D()
{
    //TODO 3d batch rendering
}

void Renderer::flushTriangles()
{
    drawBatchedTriangles();
}

// helpers
void Renderer::prepareCulling(const Camera* camera, Culling& culling) const
{
    auto director = Director::getInstance();
    culling.camera = camera;
    culling.viewProjection = camera->getViewProjectionMatrix();
    culling.visibleRect.setRect(director->getVisibleOrigin().x, director->getVisibleOrigin().y, director->getVisibleSize().width, director->getVisibleSize().height);
    culling.winSize = director->getWinSize();
}

void Renderer::beginVisit(const Camera* camera)
{
    _isVisiting = true;
    auto scene = Director::getInstance()->getRunningScene();
    if (!camera || !scene || scene->_defaultCamera != camera)
        return; // Only the default camera culls.

    Culling current;
    prepareCulling(camera, current);
    const bool same = _cullingId && memcmp(current.viewProjection.m, _culling.viewProjection.m, sizeof(current.viewProjection.m)) == 0
        && current.visibleRect.equals(_culling.visibleRect) && current.winSize.equals(_culling.winSize);
    if (!same && ++_cullingId == 0)
        ++_cullingId;
    _culling = current;
}

void Renderer::endVisit()
{
    _culling.camera = nullptr;
    _isVisiting = false;
}

bool Renderer::updateVisibility(bool isVisible, uint32_t& cullingId, const Mat4& transform, const Size& size, bool isTransformUpdated)
{
    auto visitingCamera = Camera::getVisitingCamera();
    if (visitingCamera == nullptr)
    {
        cullingId = 0;
        return true;
    }
    // XXX: checkVisibility() always returns true for a camera other than the default one
    const uint32_t current = visitingCamera == Camera::getDefaultCamera() ? getCullingId() : 0;
    if (!current || current != cullingId || isTransformUpdated)
        isVisible = checkVisibility(transform, size);
    cullingId = current;
    return isVisible;
}

bool Renderer::checkVisibility(const Mat4 &transform, const Size &size)
{
    auto scene = Director::getInstance()->getRunningScene();
    auto camera = Camera::getVisitingCamera();

    //If draw to Rendertexture, return true directly.
    // only cull the default camera. The culling algorithm is valid for default camera.
    if (!scene || !camera || scene->_defaultCamera != camera)
        return true;

    Culling current;
    if (_culling.camera != camera)
        prepareCulling(camera, current);
    const Culling& culling = _culling.camera == camera ? _culling : current;

    // transform center point to screen space, as Camera::projectGL() does
    float hSizeX = size.width/2;
    float hSizeY = size.height/2;
    Vec3 v3p(hSizeX, hSizeY, 0);
    transform.transformPoint(&v3p);
    Vec4 clipPos;
    culling.viewProjection.transformVector(Vec4(v3p.x, v3p.y, v3p.z, 1.0f), &clipPos);
    CCASSERT(clipPos.w != 0.0f, "clipPos.w can't be 0.0f!");
    const Vec2 v2p((clipPos.x / clipPos.w + 1.0f) * 0.5f * culling.winSize.width, (clipPos.y / clipPos.w + 1.0f) * 0.5f * culling.winSize.height);

    // convert content size to world coordinates
    float wshw = std::max(fabsf(hSizeX * transform.m[0] + hSizeY * transform.m[4]), fabsf(hSizeX * transform.m[0] - hSizeY * transform.m[4]));
    float wshh = std::max(fabsf(hSizeX * transform.m[1] + hSizeY * transform.m[5]), fabsf(hSizeX * transform.m[1] - hSizeY * transform.m[5]));

    // enlarge visible rect half size in screen coord
    Rect visibleRect = culling.visibleRect;
    visibleRect.origin.x -= wshw;
    visibleRect.origin.y -= wshh;
    visibleRect.size.width += wshw * 2;
    visibleRect.size.height += wshh * 2;
    bool ret = visibleRect.containsPoint(v2p);
    return ret;
}

void Renderer::beginRenderPass(RenderCommand* cmd)
{
    // What is attached is a matter of the render target, whether it is tested one of the depth stencil state.
    auto renderPassDescriptor = _renderPassDescriptor;
    renderPassDescriptor.depthTestEnabled |= _depthStencilDescriptor.depthTestEnabled;
    renderPassDescriptor.stencilTestEnabled |= _depthStencilDescriptor.stencilTestEnabled;

     _commandBuffer->beginRenderPass(renderPassDescriptor);
     _commandBuffer->setViewport(_viewport.x, _viewport.y, _viewport.w, _viewport.h);
     _commandBuffer->setCullMode(_cullMode);
     _commandBuffer->setWinding(_winding);
     _commandBuffer->setScissorRect(_scissorState.isEnabled, _scissorState.rect.x, _scissorState.rect.y, _scissorState.rect.width, _scissorState.rect.height);
     _commandBuffer->setBlend(cmd->getPipelineDescriptor().blendDescriptor);
     _commandBuffer->setDepthStencil(renderPassDescriptor.needDepthStencilAttachment() ? &_depthStencilDescriptor : nullptr);

    _commandBuffer->setStencilReferenceValue(_stencilRef);
}

void Renderer::setRenderTarget(RenderTargetFlag flags, Texture2D* colorAttachment, Texture2D* depthAttachment, Texture2D* stencilAttachment)
{
    _renderTargetFlag = flags;
    if (flags & RenderTargetFlag::COLOR)
    {
        _renderPassDescriptor.needColorAttachment = true;
        if (colorAttachment)
            _renderPassDescriptor.colorAttachmentsTexture[0] = colorAttachment->getBackendTexture();
        else
            _renderPassDescriptor.colorAttachmentsTexture[0] = nullptr;

        _colorAttachment = colorAttachment;
    }
    else
    {
        _colorAttachment = nullptr;
        _renderPassDescriptor.needColorAttachment = false;
        _renderPassDescriptor.colorAttachmentsTexture[0] = nullptr;
    }

    if (flags & RenderTargetFlag::DEPTH)
    {
        _renderPassDescriptor.depthTestEnabled = true;
        if (depthAttachment)
            _renderPassDescriptor.depthAttachmentTexture = depthAttachment->getBackendTexture();
        else
            _renderPassDescriptor.depthAttachmentTexture = nullptr;

        _depthAttachment = depthAttachment;
    }
    else
    {
        _renderPassDescriptor.depthTestEnabled = false;
        _renderPassDescriptor.depthAttachmentTexture = nullptr;
        _depthAttachment = nullptr;
    }

    if (flags & RenderTargetFlag::STENCIL)
    {
        _stencilAttachment = stencilAttachment;
        _renderPassDescriptor.stencilTestEnabled = true;
        if (_stencilAttachment)
            _renderPassDescriptor.stencilAttachmentTexture = stencilAttachment->getBackendTexture();
        else
            _renderPassDescriptor.stencilAttachmentTexture = nullptr;
    }
    else
    {
        _stencilAttachment = nullptr;
        _renderPassDescriptor.stencilTestEnabled = false;
        _renderPassDescriptor.stencilAttachmentTexture = nullptr;
    }
}

void Renderer::pushRenderTarget(RenderTargetFlag flags, Texture2D* colorAttachment, Texture2D* depthAttachment, Texture2D* stencilAttachment, const Viewport& viewport)
{
    _renderTargetStack.push_back({_renderTargetFlag, _colorAttachment, _depthAttachment, _stencilAttachment, _viewport, _scissorState, _depthStencilDescriptor, _stencilRef, _stencilLayer});
    setRenderTarget(flags, colorAttachment, depthAttachment, stencilAttachment);
    _stencilLayer = -1;
    _viewport = viewport;
    setScissorTest(false);
    setStencilTest(false);
}

void Renderer::popRenderTarget()
{
    CCASSERT(!_renderTargetStack.empty(), "popRenderTarget() without pushRenderTarget()");
    if (_renderTargetStack.empty())
        return;
    const auto state = _renderTargetStack.back();
    _renderTargetStack.pop_back();
    setRenderTarget(state.flags, state.colorAttachment, state.depthAttachment, state.stencilAttachment);
    _viewport = state.viewport;
    _scissorState = state.scissorState;
    _depthStencilDescriptor = state.depthStencil;
    _stencilRef = state.stencilRef;
    _stencilLayer = state.stencilLayer;
}

void Renderer::requireStencil()
{
    // The window has one. If there is a depth texture without a stencil, no other texture can be combined with it.
    if (!_colorAttachment || (_renderTargetFlag & RenderTargetFlag::STENCIL) || (_renderTargetFlag & RenderTargetFlag::DEPTH))
        return;

    const int width = _colorAttachment->getPixelsWide(), height = _colorAttachment->getPixelsHigh();
    auto spare = std::find_if(_spareStencils.begin(), _spareStencils.end(), [&](const SpareStencil& candidate) {
        return candidate.texture->getPixelsWide() == width && candidate.texture->getPixelsHigh() == height
            && std::none_of(_renderTargetStack.begin(), _renderTargetStack.end(), [&](const RenderTargetState& state) { return state.stencilAttachment == candidate.texture; });
    });
    if (spare == _spareStencils.end())
    {
        backend::TextureDescriptor descriptor;
        descriptor.width = width;
        descriptor.height = height;
        descriptor.textureUsage = backend::TextureUsage::RENDER_TARGET;
        descriptor.textureFormat = backend::PixelFormat::D24S8;
        auto texture = backend::Device::getInstance()->newTexture(descriptor);
        SpareStencil created;
        created.texture.weakAssign(new Texture2D());
        created.texture->initWithBackendTexture(texture);
        texture->release();
        spare = _spareStencils.insert(_spareStencils.end(), std::move(created));
    }
    spare->unusedFrames = 0;
    setRenderTarget(RenderTargetFlag::COLOR | RenderTargetFlag::DEPTH | RenderTargetFlag::STENCIL, _colorAttachment, spare->texture, spare->texture);

    backend::RenderPassDescriptor descriptor;
    descriptor.clearDepthValue = 1;
    descriptor.needClearDepth = descriptor.needClearStencil = true;
    descriptor.depthTestEnabled = descriptor.stencilTestEnabled = true;
    descriptor.depthAttachmentTexture = descriptor.stencilAttachmentTexture = spare->texture->getBackendTexture();
    _commandBuffer->beginRenderPass(descriptor);
    _commandBuffer->endRenderPass();
}

void Renderer::clear(ClearFlag flags, const Color4F& color, float depth, unsigned int stencil, float globalOrder)
{
    _clearFlag = flags;

    // Used again after the next render(), as every frame has a clear.
    if (_usedClearCommands == _clearCommands.size())
        _clearCommands.emplace_back(new ClearCommand());
    auto command = _clearCommands[_usedClearCommands++].get();
    command->init(globalOrder);
    command->setNativeCallbacks(false);
    command->flags = flags;
    command->color = color;
    command->depth = depth;
    command->stencil = stencil;
    command->func = [this, command]() -> void {
        const auto flags = command->flags;
        const auto& color = command->color;
        backend::RenderPassDescriptor descriptor;

        if (flags & ClearFlag::COLOR)
        {
            _clearColor = color;
            descriptor.clearColorValue = {color.r, color.g, color.b, color.a};
            descriptor.needClearColor = true;
            descriptor.needColorAttachment = true;
            descriptor.colorAttachmentsTexture[0] = _renderPassDescriptor.colorAttachmentsTexture[0];
        }
        if (flags & ClearFlag::DEPTH)
        {
            descriptor.clearDepthValue = command->depth;
            descriptor.needClearDepth = true;
            descriptor.depthTestEnabled = true;
            descriptor.depthAttachmentTexture = _renderPassDescriptor.depthAttachmentTexture;
        }
        if (flags & ClearFlag::STENCIL)
        {
            descriptor.clearStencilValue = command->stencil;
            descriptor.needClearStencil = true;
            descriptor.stencilTestEnabled = true;
            descriptor.stencilAttachmentTexture = _renderPassDescriptor.stencilAttachmentTexture;
        }

        _commandBuffer->beginRenderPass(descriptor);
        _commandBuffer->endRenderPass();
    };
    addCommand(command);
}

Texture2D* Renderer::getColorAttachment() const
{
    return _colorAttachment;
}

Texture2D* Renderer::getDepthAttachment() const
{
    return _depthAttachment;
}

Texture2D* Renderer::getStencilAttachment() const
{
    return _stencilAttachment;
}

const Color4F& Renderer::getClearColor() const
{
    return _clearColor;
}

float Renderer::getClearDepth() const
{
    return _renderPassDescriptor.clearDepthValue;
}

unsigned int Renderer::getClearStencil() const
{
    return _renderPassDescriptor.clearStencilValue;
}

ClearFlag Renderer::getClearFlag() const
{
    return _clearFlag;
}

RenderTargetFlag Renderer::getRenderTargetFlag() const
{
    return _renderTargetFlag;
}

void Renderer::setScissorTest(bool enabled)
{
    _scissorState.isEnabled = enabled;
}

bool Renderer::getScissorTest() const
{
    return _scissorState.isEnabled;
}

const ScissorRect& Renderer::getScissorRect() const
{
    return _scissorState.rect;
}

void Renderer::setScissorRect(float x, float y, float width, float height)
{
    _scissorState.rect.x = x;
    _scissorState.rect.y = y;
    _scissorState.rect.width = width;
    _scissorState.rect.height = height;
}

void Renderer::pushStateBlock()
{
    StateBlock block;
    block.depthTest = getDepthTest();
    block.depthWrite = getDepthWrite();
    block.cullMode = getCullMode();
    _stateBlockStack.emplace_back(block);
}

void Renderer::popStateBlock()
{
    auto & block = _stateBlockStack.back();
    setDepthTest(block.depthTest);
    setDepthWrite(block.depthWrite);
    setCullMode(block.cullMode);
    _stateBlockStack.pop_back();
}

NS_CC_END
