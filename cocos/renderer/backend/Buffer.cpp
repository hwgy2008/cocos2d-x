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


#include "Buffer.h"
#include "Device.h"
#include "base/ccMacros.h"
#include "platform/CCPlatformMacros.h"
#include "thread/FrameScheduler.h"

#include <cstdlib>
#include <cstring>

CC_BACKEND_BEGIN

Buffer::Buffer(std::size_t size, BufferType type, BufferUsage usage)
: _usage(usage)
, _type(type)
, _size(size)
{
    recordCreate();
}

Buffer::~Buffer()
{
    if (auto device = this->device())
        device->destroy(_handle);
}

void Buffer::recordCreate()
{
    auto device = recordingDevice("create a buffer");
    if (!device)
        return;
    if (!_handle.isValid())
        _handle = device->allocateBufferHandle();
    if (auto command = device->scheduler().packet().push<CreateBufferCommand>())
    {
        command->buffer = _handle;
        command->capacity = static_cast<uint32_t>(_size);
        command->type = _type;
        command->usage = _usage;
    }
}

bool Buffer::recordUpdate(const void* data, std::size_t offset, std::size_t size, bool replaceAll)
{
    auto device = recordingDevice("update a buffer");
    if (!device)
        return false;
    auto& packet = device->scheduler().packet();

    // Content that fits a chunk shares the packet's memory. Bigger ones are rare, one-off uploads that would
    // otherwise keep a chunk of their size around, so they are freed right after the upload.
    const void* stored = nullptr;
    int32_t payload = -1;
    if (size <= ChunkPool::CHUNK_SIZE)
    {
        stored = packet.copyData(data, size);
    }
    else if (auto copy = std::malloc(size))
    {
        std::memcpy(copy, data, size);
        payload = packet.addPayload({std::shared_ptr<void>(copy, std::free), size});
        stored = copy;
    }
    auto command = stored ? packet.push<UpdateBufferCommand>() : nullptr;
    if (!command)
    {
        CCLOGERROR("cocos2d: out of memory, a buffer update of %d bytes is lost", static_cast<int>(size));
        return false;
    }
    command->buffer = _handle;
    command->data = stored;
    command->offset = static_cast<uint32_t>(offset);
    command->size = static_cast<uint32_t>(size);
    command->payload = payload;
    command->replaceAll = replaceAll;
    device->scheduler().enforceUploadBudget();
    return true;
}

void Buffer::updateData(void* data, std::size_t size)
{
    CCASSERT(size && size <= _size, "buffer size overflow");
    if (!size || size > _size)
        return;
    if (_usage == BufferUsage::STREAM)
    {
        if (auto memory = replaceData(size))
            std::memcpy(memory, data, size);
        return;
    }
    _contentLost = !recordUpdate(data, 0, size, true);
    _allocated = size;
    storeForRestore(data, 0, size);
}

void Buffer::updateSubData(void* data, std::size_t offset, std::size_t size)
{
    CCASSERT(_allocated != 0, "updateData should be invoke before updateSubData");
    CCASSERT(offset <= _allocated && size <= _allocated - offset, "buffer size overflow");
    CCASSERT(_usage != BufferUsage::STREAM, "the content of a stream can only be replaced as a whole");
    if (offset > _allocated || size > _allocated - offset || _usage == BufferUsage::STREAM)
        return;
    if (!recordUpdate(data, offset, size, false))
        _contentLost = true;
    storeForRestore(data, offset, size);
}

void* Buffer::replaceData(std::size_t size, std::size_t stride)
{
    CCASSERT(size && size <= _size, "buffer size overflow");
    CCASSERT(stride, "vertices have a size");
    auto device = size && size <= _size && stride ? recordingDevice("update a buffer") : nullptr;
    if (!device)
        return nullptr;
    auto& packet = device->scheduler().packet();
    const bool isStream = _usage == BufferUsage::STREAM;
    auto memory = isStream ? packet.allocateStream(_type, size, stride) : packet.allocateData(size);
    auto command = memory ? packet.push<UpdateBufferCommand>() : nullptr;
    _contentLost = !command;
    if (!command)
        return nullptr;
    command->buffer = _handle;
    command->data = memory;
    command->size = static_cast<uint32_t>(size);
    command->payload = -1;
    command->replaceAll = 1;
    if (isStream)
        command->streamChunk = static_cast<uint32_t>(packet.streamChunks(_type).size() - 1);
    _allocated = size;
    return memory;
}

void Buffer::usingDefaultStoredData(bool needDefaultStoredData)
{
    _needDefaultStoredData = needDefaultStoredData;
    if (!needDefaultStoredData)
        std::vector<char>().swap(_stored);
}

void Buffer::storeForRestore(const void* data, std::size_t offset, std::size_t size)
{
#if CC_ENABLE_CACHE_TEXTURE_DATA
    if (!_needDefaultStoredData || BufferUsage::STATIC != _usage)
        return;
    _stored.resize(_allocated);
    std::memcpy(_stored.data() + offset, data, size);
#endif
}

void Buffer::restoreAfterContextLoss()
{
    recordCreate();
    if (!_stored.empty())
    {
        _contentLost = !recordUpdate(_stored.data(), 0, _stored.size(), true);
    }
    else if (_allocated)
    {
        // The owner refills it; until then partial updates must find storage of the old size. Streams have none.
        auto memory = _usage == BufferUsage::STREAM ? nullptr : replaceData(_allocated);
        if (memory)
            std::memset(memory, 0, _allocated);
        _contentLost = true;
    }
}

std::string Buffer::describe() const
{
    return std::string(_type == BufferType::VERTEX ? "vertex buffer of " : "index buffer of ") + std::to_string(_size);
}

CC_BACKEND_END
