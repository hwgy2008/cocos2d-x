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

#include "FramePacket.h"

#include "base/ccMacros.h"

#include <algorithm>
#include <cstring>
#include <utility>

CC_BACKEND_BEGIN

ChunkPool::ChunkPool()
{
    fillReserve();
}

ChunkPool::~ChunkPool()
{
    freeIdleChunks();
    free(_reserve);
}

ChunkPool::Chunk ChunkPool::acquire(std::size_t bytes, Purpose purpose)
{
    const auto wanted = std::max(bytes, CHUNK_SIZE);
    auto chunk = takeIdle(wanted);
    if (!chunk.data)
        chunk = allocate(wanted);
    if (chunk.data)
        return chunk;

    // Chunks of other sizes are of no use here, and those the executor is done with may be the last memory there is.
    freeIdleChunks();
    chunk = allocate(wanted);
    if (!chunk.data && _reclaim)
    {
        _reclaim();
        // Taken before the others are freed: somebody else could be faster to get that memory.
        chunk = takeIdle(wanted);
        if (!chunk.data)
        {
            freeIdleChunks();
            chunk = allocate(wanted);
        }
    }
    if (!chunk.data && purpose == Purpose::COMMANDS && bytes <= _reserve.capacity)
    {
        chunk = std::exchange(_reserve, {});
        _idleBytes -= chunk.capacity;
    }
    if (!chunk.data)
        CCLOGERROR("cocos2d: out of memory, %d bytes to draw with are missing", static_cast<int>(bytes));
    return chunk;
}

ChunkPool::Chunk ChunkPool::takeIdle(std::size_t bytes)
{
    // Best fit, but never more than twice the request, so a rare huge chunk is not pinned by small users.
    auto best = _idle.end();
    for (auto it = _idle.begin(); it != _idle.end(); ++it)
    {
        if (it->capacity >= bytes && it->capacity <= bytes * 2 && (best == _idle.end() || it->capacity < best->capacity))
            best = it;
    }
    if (best == _idle.end())
        return {};
    auto chunk = *best;
    *best = _idle.back();
    _idle.pop_back();
    _idleBytes -= chunk.capacity;
    chunk.used = 0;
    chunk.idleFrames = 0;
    return chunk;
}

ChunkPool::Chunk ChunkPool::allocate(std::size_t bytes)
{
    const auto capacity = (bytes + CHUNK_SIZE - 1) / CHUNK_SIZE * CHUNK_SIZE;
    if (capacity < bytes)
        return {}; // So much that the number has overflowed.
    auto data = static_cast<std::byte*>(::operator new(capacity, std::align_val_t{ALIGNMENT}, std::nothrow));
    if (!data)
        return {};
    _allocatedBytes += capacity;
    return {data, capacity, 0, 0};
}

void ChunkPool::release(Chunk chunk)
{
    if (!chunk.data)
        return;
    _idle.push_back(chunk);
    _idleBytes += chunk.capacity;
}

void ChunkPool::fillReserve()
{
    if (_reserve.data)
        return;
    _reserve = allocate(CHUNK_SIZE);
    _idleBytes += _reserve.capacity;
}

void ChunkPool::endFrame()
{
    fillReserve();
    std::erase_if(_idle, [this](Chunk& chunk) {
        if (++chunk.idleFrames < IDLE_FRAME_LIMIT)
            return false;
        free(chunk);
        return true;
    });
}

void ChunkPool::freeIdleChunks()
{
    for (auto& chunk : _idle)
        free(chunk);
    _idle.clear();
}

void ChunkPool::free(Chunk& chunk)
{
    _allocatedBytes -= chunk.capacity;
    _idleBytes -= chunk.capacity;
    ::operator delete(chunk.data, std::align_val_t{ALIGNMENT});
    chunk.data = nullptr;
}

bool LinearArena::addChunk(std::size_t size)
{
    auto chunk = _pool.acquire(size, _purpose);
    if (!chunk.data)
        return false;
    _chunks.push_back(chunk);
    return true;
}

void LinearArena::reset()
{
    for (const auto& chunk : _chunks)
        _pool.release(chunk);
    _chunks.clear();
}

std::size_t LinearArena::usedBytes() const
{
    std::size_t bytes = 0;
    for (const auto& chunk : _chunks)
        bytes += chunk.used;
    return bytes;
}

FramePacket::FramePacket(ChunkPool& pool, std::atomic<std::size_t>& uploadBytes)
: _commands(pool, ChunkPool::Purpose::COMMANDS)
, _data(pool, ChunkPool::Purpose::DATA)
, _vertexStreams(pool, ChunkPool::Purpose::DATA)
, _indexStreams(pool, ChunkPool::Purpose::DATA)
, _uploadBytes(uploadBytes)
{
}

FramePacket::~FramePacket()
{
    std::vector<std::shared_ptr<ReadbackResult>> dropped;
    recycle(dropped);
}

std::byte* FramePacket::copyData(const void* source, std::size_t bytes)
{
    auto memory = _data.allocate(bytes);
    if (memory && bytes)
        std::memcpy(memory, source, bytes);
    return memory;
}

int32_t FramePacket::addPayload(Payload payload)
{
    _payloadBytes += payload.size;
    _uploadBytes.fetch_add(payload.size, std::memory_order_relaxed);
    _payloads.push_back(std::move(payload));
    return static_cast<int32_t>(_payloads.size() - 1);
}

void FramePacket::releasePayload(int32_t index)
{
    if (index < 0 || static_cast<std::size_t>(index) >= _payloads.size())
        return;
    auto& payload = _payloads[index];
    if (!payload.data)
        return;
    payload.data.reset();
    _uploadBytes.fetch_sub(payload.size, std::memory_order_relaxed);
}

void FramePacket::recycle(std::vector<std::shared_ptr<ReadbackResult>>& finishedReadbacks)
{
    for (std::size_t i = 0; i < _payloads.size(); ++i)
        releasePayload(static_cast<int32_t>(i));
    _payloads.clear();
    finishedReadbacks.insert(finishedReadbacks.end(), std::make_move_iterator(_readbacks.begin()), std::make_move_iterator(_readbacks.end()));
    _readbacks.clear();
    // Destroying user closures may run engine code that records again, so the list is detached first.
    auto kept = std::move(_kept);
    _kept.clear();
    _commands.reset();
    _data.reset();
    _vertexStreams.reset();
    _indexStreams.reset();
    _payloadBytes = 0;
    _commandCount = 0;
    _drawsNothing = false;
    kept.clear();
}

CC_BACKEND_END
