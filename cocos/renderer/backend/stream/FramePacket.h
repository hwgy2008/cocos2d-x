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

#include "Commands.h"

#include <atomic>
#include <functional>
#include <new>
#include <span>

CC_BACKEND_BEGIN

/** Reuses fixed-size blocks between packets and gives back the ones no recent frame needed. Main thread only. */
class ChunkPool
{
public:
    static constexpr std::size_t CHUNK_SIZE = 256 * 1024;
    static constexpr std::size_t ALIGNMENT = 16;

    struct Chunk
    {
        std::byte* data = nullptr;
        std::size_t capacity = 0;
        std::size_t used = 0;
        uint32_t idleFrames = 0;
    };

    ChunkPool();
    ~ChunkPool();
    ChunkPool(const ChunkPool&) = delete;
    ChunkPool& operator=(const ChunkPool&) = delete;

    /** What a chunk is for. */
    enum class Purpose
    {
        DATA,
        /**
         * Losing one of these has effects long after there is memory again, for example a buffer that was never created. So a
         * chunk is held in reserve for them.
         */
        COMMANDS,
    };

    /** Returns a chunk of at least `bytes`; its data is nullptr when memory is exhausted. */
    Chunk acquire(std::size_t bytes, Purpose purpose);
    void release(Chunk chunk);
    /** Call once per frame: frees chunks that stayed idle for IDLE_FRAME_LIMIT frames. */
    void endFrame();
    void freeIdleChunks();

    std::size_t allocatedBytes() const { return _allocatedBytes; }
    std::size_t usedBytes() const { return _allocatedBytes - _idleBytes; }
    /** Called when memory is exhausted, before acquire() gives up. It should release chunks that are only waited for. */
    void setReclaimer(std::function<void()> reclaim) { _reclaim = std::move(reclaim); }

private:
    static constexpr uint32_t IDLE_FRAME_LIMIT = 120;
    Chunk takeIdle(std::size_t bytes);
    Chunk allocate(std::size_t bytes);
    void free(Chunk& chunk);
    void fillReserve();

    std::vector<Chunk> _idle;
    Chunk _reserve; ///< Counted as idle.
    std::size_t _allocatedBytes = 0;
    std::size_t _idleBytes = 0;
    std::function<void()> _reclaim;
};

class LinearArena
{
public:
    LinearArena(ChunkPool& pool, ChunkPool::Purpose purpose)
    : _pool(pool)
    , _purpose(purpose)
    {
    }
    ~LinearArena() { reset(); }
    LinearArena(const LinearArena&) = delete;
    LinearArena& operator=(const LinearArena&) = delete;

    /** Begins at a multiple of `alignment` in the last chunk and is stable until reset(). nullptr when memory is exhausted. */
    std::byte* allocate(std::size_t bytes, std::size_t alignment = ChunkPool::ALIGNMENT)
    {
        if (!_chunks.empty())
        {
            auto& chunk = _chunks.back();
            const auto start = (chunk.used + alignment - 1) / alignment * alignment;
            if (start <= chunk.capacity && bytes <= chunk.capacity - start)
            {
                chunk.used = start + bytes;
                return chunk.data + start;
            }
        }
        if (!addChunk(bytes))
            return nullptr;
        _chunks.back().used = bytes;
        return _chunks.back().data;
    }
    void reset();
    std::span<const ChunkPool::Chunk> chunks() const { return _chunks; }
    std::size_t usedBytes() const;

private:
    bool addChunk(std::size_t size);

    ChunkPool& _pool;
    const ChunkPool::Purpose _purpose;
    std::vector<ChunkPool::Chunk> _chunks;
};

/** Memory handed over by the caller instead of being copied. Freed as soon as the executor has consumed it. */
struct Payload
{
    std::shared_ptr<void> data; ///< The last reference can go away on the executor's thread.
    std::size_t size = 0;
};

/**
 * One batch of recorded commands with all the data they refer to.
 * Exactly one thread owns a packet at any time: the main thread records it, submitting hands it to the
 * executor's thread, and completion hands it back. Nothing in here is synchronized on its own.
 */
class FramePacket
{
public:
    FramePacket(ChunkPool& pool, std::atomic<std::size_t>& uploadBytes);
    ~FramePacket();

    // ---- main thread, while recording

    /** Appends a command. nullptr when memory is exhausted; the command is then dropped. */
    template <Command T>
    T* push()
    {
        auto memory = _commands.allocate(alignUp(sizeof(T)));
        if (!memory)
            return nullptr;
        auto command = new (memory) T{};
        command->header = {CommandTypes::indexOf<T>(), static_cast<uint32_t>(alignUp(sizeof(T)))};
        ++_commandCount;
        _drawsNothing = std::is_same_v<T, PresentCommand> && _commandCount == 1;
        return command;
    }

    std::byte* allocateData(std::size_t bytes) { return _data.allocate(bytes); }
    std::byte* copyData(const void* source, std::size_t bytes);
    /** Memory for the content of a BufferUsage::STREAM. It is in the last one of streamChunks(). */
    std::byte* allocateStream(BufferType type, std::size_t bytes, std::size_t alignment) { return (type == BufferType::VERTEX ? _vertexStreams : _indexStreams).allocate(bytes, alignment); }
    int32_t addPayload(Payload payload);
    /** Keeps an object alive until the packet is recycled, which happens on the main thread. */
    void keepAlive(std::shared_ptr<void> object) { _kept.push_back(std::move(object)); }
    void addReadback(std::shared_ptr<ReadbackResult> result) { _readbacks.push_back(std::move(result)); }

    bool isEmpty() const { return _commandCount == 0; }
    /** Whether it only shows what earlier packets have drawn. */
    bool onlyPresents() const { return _drawsNothing; }
    std::size_t payloadBytes() const { return _payloadBytes; }
    std::size_t usedBytes() const { return _commands.usedBytes() + _data.usedBytes() + _vertexStreams.usedBytes() + _indexStreams.usedBytes(); }
    /** The contents of all streams of a type. They have chunks of their own, so that they can be uploaded at once. */
    std::span<const ChunkPool::Chunk> streamChunks(BufferType type) const { return (type == BufferType::VERTEX ? _vertexStreams : _indexStreams).chunks(); }

    /** Drops everything recorded. `finishedReadbacks` receives the readbacks whose callbacks are still due. */
    void recycle(std::vector<std::shared_ptr<ReadbackResult>>& finishedReadbacks);

    // ---- executor, after submission

    void releasePayload(int32_t index);

    /** Calls executor.execute(command) for every command, in recording order. */
    template <typename Executor>
    void replay(Executor& executor)
    {
        static constexpr auto table = makeTable<Executor>(static_cast<CommandTypes*>(nullptr));
        for (const auto& chunk : _commands.chunks())
        {
            for (std::size_t offset = 0; offset < chunk.used;)
            {
                auto header = reinterpret_cast<const CommandHeader*>(chunk.data + offset);
                if (header->type >= table.size() || header->size < sizeof(CommandHeader) || header->size > chunk.used - offset)
                {
                    executor.reportCorruptPacket(header->type, header->size);
                    return;
                }
                table[header->type](executor, header);
                offset += header->size;
            }
        }
    }

    uint64_t serial = 0;

private:
    static constexpr std::size_t alignUp(std::size_t bytes) { return (bytes + ChunkPool::ALIGNMENT - 1) & ~(ChunkPool::ALIGNMENT - 1); }

    template <typename Executor, typename... Ts>
    static consteval auto makeTable(TypeList<Ts...>*)
    {
        using Function = void (*)(Executor&, const CommandHeader*);
        return std::array<Function, sizeof...(Ts)>{
            [](Executor& executor, const CommandHeader* header) { executor.execute(*reinterpret_cast<const Ts*>(header)); }...};
    }

    LinearArena _commands;
    LinearArena _data;
    LinearArena _vertexStreams;
    LinearArena _indexStreams;
    std::vector<Payload> _payloads;
    std::vector<std::shared_ptr<void>> _kept;
    std::vector<std::shared_ptr<ReadbackResult>> _readbacks;
    std::atomic<std::size_t>& _uploadBytes; ///< Payload bytes not yet consumed, over all packets.
    std::size_t _payloadBytes = 0;
    uint32_t _commandCount = 0;
    bool _drawsNothing = false;
};

CC_BACKEND_END
