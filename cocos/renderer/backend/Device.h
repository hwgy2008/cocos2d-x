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
#include "RenderPassDescriptor.h"
#include "Texture.h"
#include "DepthStencilState.h"
#include "ProgramCache.h"
#include "DeviceInfo.h"
#include "DeviceResource.h"
#include "Handle.h"

#include "base/CCRef.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

CC_BACKEND_BEGIN

class CommandBuffer;
class Buffer;
class FrameScheduler;
class SurfaceHost;
struct VertexLayoutData;

/**
 * @addtogroup _backend
 * @{
 */

/**
 * New or create resources from Device. Use it and everything it creates on the main thread only.
 */
class CC_DLL Device : public cocos2d::Ref
{
public:
    /** 
     * Returns a shared instance of the device. The first call needs a current graphics context.
     */
    static Device* getInstance() { return _instance ? _instance : createInstance(); }

    /// The shared instance if there is one already, otherwise nullptr.
    static Device* getExistingInstance() { return _instance; }

    /**
     * Executes everything recorded, stops the render thread and frees all graphics resources.
     * Objects created by the device may outlive it; they only free their main thread part then.
     */
    static void destroyInstance();

    /**
     * New a CommandBuffer object, not auto released.
     * @return A CommandBuffer object.
     */
    CommandBuffer* newCommandBuffer();

    /**
     * New a Buffer object, not auto released.
     * @param size Specifies the size in bytes of the buffer object's new data store.
     * @param type Specifies the target buffer object. The symbolic constant must be BufferType::VERTEX or BufferType::INDEX.
     * @param usage Specifies the expected usage pattern of the data store. The symbolic constant must be BufferUsage::STATIC, BufferUsage::DYNAMIC or BufferUsage::STREAM.
     * @return A Buffer object.
     */
    Buffer* newBuffer(size_t size, BufferType type, BufferUsage usage);

    /**
     * New a TextureBackend object, not auto released.
     * @param descriptor Specifies texture description.
     * @return A TextureBackend object.
     */
    TextureBackend* newTexture(const TextureDescriptor& descriptor);

    /**
     * This property controls whether or not the drawables'
     * metal textures may only be used for framebuffer attachments (YES) or
     * whether they may also be used for texture sampling and pixel
     * read/write operations (NO).
     * @param frameBufferOnly A value of YES allows CAMetalLayer to allocate the MTLTexture objects in ways that are optimized for display purposes that makes them unsuitable for sampling. The recommended value for most applications is YES.
     * @note This interface is specificaly designed for metal.
     */
    void setFrameBufferOnly(bool frameBufferOnly);

    /**
     * Create a Program. Equal sources share one Program, so asking again is cheap.
     * @param vertexShader Specifes this is a vertex shader source.
     * @param fragmentShader Specifes this is a fragment shader source.
     * @return A Program instance.
     */
    Program* newProgram(const std::string& vertexShader, const std::string& fragmentShader);

    /**
     * Get a DeviceInfo object.
     * @return A DeviceInfo object.
     */
    inline DeviceInfo* getDeviceInfo() const { return _deviceInfo.get(); }

    // ---- for the backend itself

    FrameScheduler& scheduler() { return *_scheduler; }
    /// Different for every device that ever existed in the process, never 0.
    uint32_t getEpoch() const { return _epoch; }
    const VertexLayoutData* shareLayout(const VertexLayoutData& layout);
    void forgetProgram(Program* program);
    /// True while some texture may need its content defined before use.
    bool hasUndefinedTextures() const { return _undefinedTextures != 0; }
    void changeUndefinedTextures(int difference) { _undefinedTextures += difference; }

    BufferHandle allocateBufferHandle() { return _buffers.allocate(); }
    TextureHandle allocateTextureHandle() { return _textures.allocate(); }
    ProgramHandle allocateProgramHandle() { return _programs.allocate(); }

    /** Destroys the graphics object. On another thread than the main thread that is left to destroyPending(). */
    void destroy(BufferHandle handle);
    void destroy(TextureHandle handle);
    void destroy(ProgramHandle handle);
    /** Destroys what other threads released since the last call. Called every frame. */
    void destroyPending();

    /**
     * Creates everything again after the graphics context was lost, with the content the device knows. Files and images
     * are loaded again by VolatileTextureMgr. See Renderer::recoverContext().
     */
    void restoreResources();

    /** How many buffers, textures and programs of each kind exist, to find leaks. */
    std::map<std::string, int> listResources();

private:
    friend class DeviceResource;

    template <typename HandleType>
    class HandleAllocator
    {
    public:
        HandleType allocate()
        {
            HandleType handle;
            if (_free.empty())
            {
                _generations.push_back(1);
                handle.index = static_cast<uint32_t>(_generations.size() - 1);
            }
            else
            {
                handle.index = _free.back();
                _free.pop_back();
            }
            handle.generation = _generations[handle.index];
            return handle;
        }
        void release(HandleType handle)
        {
            ++_generations[handle.index];
            _free.push_back(handle.index);
        }

    private:
        std::vector<uint32_t> _generations{0}; ///< Index 0 stays unused.
        std::vector<uint32_t> _free;
    };

    static Device* createInstance();

    Device();
    virtual ~Device();
    void record(BufferHandle handle);
    void record(TextureHandle handle);
    void record(ProgramHandle handle);
    template <typename Handle>
    void destroyOrDefer(Handle handle, std::vector<Handle>& pending);

    static Device* _instance;
    static uint32_t _lastEpoch;

    const uint32_t _epoch;
    std::unique_ptr<FrameScheduler> _scheduler;
    std::unique_ptr<DeviceInfo> _deviceInfo; ///< Device information.
    HandleAllocator<BufferHandle> _buffers;
    HandleAllocator<TextureHandle> _textures;
    HandleAllocator<ProgramHandle> _programs;
    std::unordered_multimap<std::size_t, Program*> _programsBySource; ///< Keyed by a hash of the sources, not retained.
    std::vector<std::unique_ptr<VertexLayoutData>> _layouts; ///< One per distinct content, a handful per game.
    std::atomic<int> _undefinedTextures{0};

    // Destructors run on any thread, so what they change is locked. Creating is only possible on the main thread.
    std::mutex _mutex;
    DeviceResource* _firstResource = nullptr;
    std::vector<BufferHandle> _pendingBuffers;
    std::vector<TextureHandle> _pendingTextures;
    std::vector<ProgramHandle> _pendingPrograms;
    std::atomic<bool> _hasPending{false};
};

//end of _backend group
/// @}
CC_BACKEND_END
