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


#include "Device.h"
#include "Buffer.h"
#include "CommandBuffer.h"
#include "base/CCConsole.h"
#include "platform/CCPlatformMacros.h"
#include "thread/FrameScheduler.h"

#include <algorithm>
#include <new>

CC_BACKEND_BEGIN

namespace {

class CapsDeviceInfo final : public DeviceInfo
{
public:
    explicit CapsDeviceInfo(const DeviceCaps& caps)
    : _caps(caps)
    {
        init();
    }
    bool init() override
    {
        _maxAttributes = _caps.maxVertexAttributes;
        _maxTextureSize = _caps.maxTextureSize;
        _maxTextureUnits = _caps.maxTextureUnits;
        _maxSamplesAllowed = _caps.maxSamples;
        _glesVersion = _caps.glesVersion;
        return true;
    }
    const char* getVendor() const override { return _caps.vendor.c_str(); }
    const char* getRenderer() const override { return _caps.renderer.c_str(); }
    const char* getVersion() const override { return _caps.version.c_str(); }
    const char* getExtension() const override { return _caps.extensions.c_str(); }
    bool checkForFeatureSupported(FeatureType feature) override
    {
        const auto index = static_cast<std::size_t>(feature);
        return index < std::size(_caps.features) && _caps.features[index];
    }

private:
    const DeviceCaps _caps;
};

} // namespace

Device* Device::_instance = nullptr;
uint32_t Device::_lastEpoch = 0;

Device* Device::createInstance()
{
    _instance = new Device();
    return _instance;
}

void Device::destroyInstance()
{
    if (!_instance)
        return;
    ProgramCache::destroyInstance();
    auto device = _instance;
    device->_scheduler->stopThread();
    device->_scheduler->flush();
    _instance = nullptr;
    device->release();
}

Device::Device()
: _epoch(++_lastEpoch)
, _scheduler(new FrameScheduler())
, _deviceInfo(new CapsDeviceInfo(_scheduler->executor().caps()))
{
}

Device::~Device()
{
    // Members of DeviceResource unlink themselves only from a living device.
    for (auto resource = _firstResource; resource;)
    {
        auto next = resource->_next;
        resource->_previous = resource->_next = nullptr;
        resource = next;
    }
}

void Device::restoreResources()
{
    // The list starts with the newest resource. Creation order lets a resource rely on older ones.
    std::vector<DeviceResource*> resources;
    for (auto resource = _firstResource; resource; resource = resource->_next)
        resources.push_back(resource);
    std::for_each(resources.rbegin(), resources.rend(), [](DeviceResource* resource) { resource->restoreAfterContextLoss(); });
}

std::map<std::string, int> Device::listResources()
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::map<std::string, int> counts;
    for (auto resource = _firstResource; resource; resource = resource->_next)
        ++counts[resource->describe()];
    return counts;
}

template <typename Handle>
void Device::destroyOrDefer(Handle handle, std::vector<Handle>& pending)
{
    if (!handle.isValid())
        return;
    if (_scheduler->isMainThread())
    {
        record(handle);
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    pending.push_back(handle);
    _hasPending.store(true, std::memory_order_release);
}

void Device::destroy(BufferHandle handle)
{
    destroyOrDefer(handle, _pendingBuffers);
}

void Device::destroy(TextureHandle handle)
{
    destroyOrDefer(handle, _pendingTextures);
}

void Device::destroy(ProgramHandle handle)
{
    destroyOrDefer(handle, _pendingPrograms);
}

void Device::destroyPending()
{
    if (!_hasPending.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::mutex> lock(_mutex);
    const auto recordAll = [this](auto& pending) {
        for (const auto handle : pending)
            record(handle);
        pending.clear();
    };
    recordAll(_pendingBuffers);
    recordAll(_pendingTextures);
    recordAll(_pendingPrograms);
    _hasPending.store(false, std::memory_order_relaxed);
}

void Device::record(BufferHandle handle)
{
    if (auto command = _scheduler->packet().push<DestroyBufferCommand>())
        command->buffer = handle;
    _buffers.release(handle);
}

void Device::record(TextureHandle handle)
{
    if (auto command = _scheduler->packet().push<DestroyTextureCommand>())
        command->texture = handle;
    _textures.release(handle);
}

void Device::record(ProgramHandle handle)
{
    if (auto command = _scheduler->packet().push<DestroyProgramCommand>())
        command->program = handle;
    _programs.release(handle);
}

const VertexLayoutData* Device::shareLayout(const VertexLayoutData& layout)
{
    for (const auto& known : _layouts)
    {
        if (known->stride == layout.stride && known->stepMode == layout.stepMode && known->attributeCount == layout.attributeCount && std::equal(layout.attributes.begin(), layout.attributes.begin() + layout.attributeCount, known->attributes.begin()))
            return known.get();
    }
    _layouts.push_back(std::make_unique<VertexLayoutData>(layout));
    _layouts.back()->id = static_cast<uint32_t>(_layouts.size());
    return _layouts.back().get();
}

CommandBuffer* Device::newCommandBuffer()
{
    return new (std::nothrow) CommandBuffer();
}

Buffer* Device::newBuffer(std::size_t size, BufferType type, BufferUsage usage)
{
    return new (std::nothrow) Buffer(size, type, usage);
}

TextureBackend* Device::newTexture(const TextureDescriptor& descriptor)
{
    if (descriptor.textureType == TextureType::TEXTURE_CUBE)
        return new (std::nothrow) TextureCubemapBackend(descriptor);
    return new (std::nothrow) Texture2DBackend(descriptor);
}

Program* Device::newProgram(const std::string& vertexShader, const std::string& fragmentShader)
{
    if (!_scheduler->isMainThread())
        return new (std::nothrow) Program(vertexShader, fragmentShader); // Reports the mistake. Nobody else may get this one.

    // Nodes ask for the same few programs again and again, and compiling one takes milliseconds.
    std::unique_lock<std::mutex> lock(_mutex);
    const auto key = std::hash<std::string>()(vertexShader) * 31 + std::hash<std::string>()(fragmentShader);
    auto range = _programsBySource.equal_range(key);
    for (auto it = range.first; it != range.second; ++it)
    {
        auto known = it->second;
        if (known->getVertexShader() == vertexShader && known->getFragmentShader() == fragmentShader)
        {
            known->retain();
            return known;
        }
    }
    lock.unlock();
    auto program = new (std::nothrow) Program(vertexShader, fragmentShader);
    lock.lock();
    if (program)
        _programsBySource.emplace(key, program);
    return program;
}

void Device::forgetProgram(Program* program)
{
    std::lock_guard<std::mutex> lock(_mutex);
    const auto known = std::find_if(_programsBySource.begin(), _programsBySource.end(), [program](const std::pair<const std::size_t, Program*>& item) { return item.second == program; });
    if (known != _programsBySource.end())
        _programsBySource.erase(known);
}

void Device::setFrameBufferOnly(bool frameBufferOnly)
{
    if (auto command = _scheduler->packet().push<SetFrameBufferOnlyCommand>())
        command->frameBufferOnly = frameBufferOnly;
}

DeviceResource::DeviceResource()
{
    auto device = Device::getInstance();
    if (!device->scheduler().isMainThread())
    {
        cocos2d::log("cocos2d: graphics resources must be created on the main thread, use Scheduler::performFunctionInCocosThread");
        return;
    }
    _deviceEpoch = device->getEpoch();
    std::lock_guard<std::mutex> lock(device->_mutex);
    _next = device->_firstResource;
    if (_next)
        _next->_previous = this;
    device->_firstResource = this;
}

DeviceResource::~DeviceResource()
{
    auto device = this->device();
    if (!device)
        return;
    std::lock_guard<std::mutex> lock(device->_mutex);
    if (_previous)
        _previous->_next = _next;
    else
        device->_firstResource = _next;
    if (_next)
        _next->_previous = _previous;
}

Device* DeviceResource::device() const
{
    auto device = Device::_instance;
    return device && device->getEpoch() == _deviceEpoch ? device : nullptr;
}

Device* DeviceResource::recordingDevice(const char* operation) const
{
    auto device = this->device();
    if (!device)
        return nullptr;
    if (device->scheduler().isMainThread())
        return device;
    cocos2d::log("cocos2d: cannot %s outside the main thread, use Scheduler::performFunctionInCocosThread", operation);
    return nullptr;
}

CC_BACKEND_END
