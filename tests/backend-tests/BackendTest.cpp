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

#include "ModelExecutor.h"

#include "base/CCRefPtr.h"
#include "renderer/backend/Buffer.h"
#include "renderer/backend/CommandBuffer.h"
#include "renderer/backend/Device.h"
#include "renderer/backend/Program.h"
#include "renderer/backend/Texture.h"
#include "renderer/backend/thread/FrameScheduler.h"

#include <cstdlib>
#include <cstring>
#include <new>

using namespace cocos2d;
using namespace cocos2d::backend;

namespace {

/** So many chunks can still be allocated, any number if negative. */
std::atomic<int> s_allocationsLeft{-1};
std::atomic<int> s_failedAllocations{0};

} // namespace

// Only the memory of packets is allocated in this way.
void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    if (s_allocationsLeft == 0)
    {
        ++s_failedAllocations;
        return nullptr;
    }
    if (s_allocationsLeft > 0)
        --s_allocationsLeft;
#ifdef _WIN32
    return _aligned_malloc(size, static_cast<std::size_t>(alignment));
#else
    void* memory = nullptr;
    return posix_memalign(&memory, static_cast<std::size_t>(alignment), size) ? nullptr : memory;
#endif
}

void operator delete(void* memory, std::align_val_t) noexcept
{
#ifdef _WIN32
    _aligned_free(memory);
#else
    std::free(memory);
#endif
}

namespace {

class TestSurface final : public SurfaceHost
{
public:
    bool attachToThread() override
    {
        attachedOn = std::this_thread::get_id();
        ++attaches;
        return std::this_thread::get_id() == creator || allowOtherThreads;
    }
    void detachFromThread() override { ++detaches; }
    bool sharesMainThread() const override { return isShared; }
    bool ensureContext() override
    {
        const bool isIntact = !losesContext;
        losesContext = false;
        return isIntact;
    }
    bool present() override
    {
        return true;
    }

    const std::thread::id creator = std::this_thread::get_id();
    std::thread::id attachedOn;
    bool allowOtherThreads = true;
    bool isShared = false;
    bool losesContext = false;
    int attaches = 0;
    int detaches = 0;
};

/** A device with the model executor for the duration of one test. */
class DeviceFixture
{
public:
    explicit DeviceFixture(bool threaded = false)
    {
        ModelExecutor::reset();
        setRenderExecutorFactory([](ExecutorReports& reports) -> std::unique_ptr<RenderExecutor> { return std::make_unique<ModelExecutor>(reports); });
        device = Device::getInstance();
        commands.weakAssign(device->newCommandBuffer());
        device->scheduler().setSurface(&surface);
        if (threaded)
            device->scheduler().startThread();
    }
    ~DeviceFixture()
    {
        ModelExecutor::shared().blocked = false;
        commands = nullptr;
        close();
        setRenderExecutorFactory(nullptr);
    }
    void close()
    {
        Device::destroyInstance();
        device = nullptr;
    }

    FrameScheduler& scheduler() { return device->scheduler(); }
    RefPtr<Buffer> newBuffer(std::size_t size, BufferType type = BufferType::VERTEX)
    {
        RefPtr<Buffer> buffer;
        buffer.weakAssign(device->newBuffer(size, type, BufferUsage::DYNAMIC));
        return buffer;
    }
    RefPtr<Texture2DBackend> newTexture(uint32_t width, uint32_t height)
    {
        TextureDescriptor descriptor;
        descriptor.width = width;
        descriptor.height = height;
        RefPtr<Texture2DBackend> texture;
        texture.weakAssign(static_cast<Texture2DBackend*>(device->newTexture(descriptor)));
        return texture;
    }
    RefPtr<ProgramState> newState(const std::string& source = "program")
    {
        auto program = device->newProgram(source, "fragment");
        RefPtr<ProgramState> state;
        state.weakAssign(new ProgramState(program));
        program->release();
        return state;
    }
    void draw(ProgramState* state, Buffer* buffer)
    {
        commands->beginRenderPass(RenderPassDescriptor());
        commands->setViewport(0, 0, 4, 4);
        commands->setVertexBuffer(buffer);
        commands->setProgramState(state);
        commands->drawArrays(PrimitiveType::TRIANGLE, 0, 3);
        commands->endRenderPass();
    }

    TestSurface surface;
    Device* device = nullptr;
    RefPtr<CommandBuffer> commands;
};

/** Counts live copies, to see when and where the engine lets go of a closure. */
struct Tracker
{
    Tracker(int& alive, std::thread::id& destroyedOn)
    : _alive(&alive)
    , _destroyedOn(&destroyedOn)
    {
        ++alive;
    }
    Tracker(const Tracker& other)
    : _alive(other._alive)
    , _destroyedOn(other._destroyedOn)
    {
        ++*_alive;
    }
    ~Tracker()
    {
        --*_alive;
        *_destroyedOn = std::this_thread::get_id();
    }
    int* _alive;
    std::thread::id* _destroyedOn;
};

struct ReplayRecorder
{
    void execute(const UpdateBufferCommand& command) { sizes.push_back(command.size); }
    template <typename Command>
    void execute(const Command&)
    {
        sizes.push_back(0);
    }
    void reportCorruptPacket(uint32_t, uint32_t) { corrupt = true; }
    std::vector<uint32_t> sizes;
    bool corrupt = false;
};

struct PassCounter
{
    void execute(const BeginPassCommand&) { ++passes; }
    template <typename Command>
    void execute(const Command&)
    {
    }
    void reportCorruptPacket(uint32_t, uint32_t) {}
    int passes = 0;
};

} // namespace

// --------------------------------------------------------------------------------------- packets and memory

TEST(PacketKeepsOrderAcrossChunks)
{
    ChunkPool pool;
    std::atomic<std::size_t> uploads{0};
    FramePacket packet(pool, uploads);
    const uint32_t count = 20000; // Several chunks of commands.
    for (uint32_t i = 0; i < count; ++i)
    {
        auto command = packet.push<UpdateBufferCommand>();
        command->size = i;
        CHECK(reinterpret_cast<uintptr_t>(command) % 16 == 0, "command " << i << " is not aligned");
        if (i % 1000 == 0)
            packet.push<PresentCommand>();
    }
    CHECK(pool.allocatedBytes() > ChunkPool::CHUNK_SIZE * 2, "the test must span chunks, uses " << pool.allocatedBytes());
    ReplayRecorder recorder;
    packet.replay(recorder);
    uint32_t next = 0;
    bool ordered = !recorder.corrupt;
    for (auto size : recorder.sizes)
        if (size && size != ++next)
            ordered = false;
    CHECK(ordered, "commands were replayed out of order after " << next);
    CHECK_EQUAL(next, count - 1, "last command replayed");
}

TEST(PacketDataIsAlignedAndSeparate)
{
    ChunkPool pool;
    std::atomic<std::size_t> uploads{0};
    FramePacket packet(pool, uploads);
    const std::size_t sizes[] = {0, 1, 15, 16, 17, 1000, ChunkPool::CHUNK_SIZE - 16, ChunkPool::CHUNK_SIZE, ChunkPool::CHUNK_SIZE + 1, 5 * ChunkPool::CHUNK_SIZE};
    std::vector<std::pair<std::byte*, std::size_t>> blocks;
    for (int round = 0; round < 3; ++round)
    {
        for (auto size : sizes)
        {
            auto memory = packet.allocateData(size);
            CHECK(memory && reinterpret_cast<uintptr_t>(memory) % 16 == 0, "block of " << size << " bytes is missing or not aligned");
            memset(memory, static_cast<int>(blocks.size()), size);
            blocks.push_back({memory, size});
        }
    }
    for (std::size_t i = 0; i < blocks.size(); ++i)
        for (std::size_t k = 0; k < blocks[i].second; k += 97)
            if (blocks[i].first[k] != static_cast<std::byte>(i))
            {
                CHECK(false, "block " << i << " was overwritten at " << k);
                break;
            }
}

TEST(CorruptPacketIsReportedNotExecuted)
{
    ChunkPool pool;
    std::atomic<std::size_t> uploads{0};
    for (int kind = 0; kind < 3; ++kind)
    {
        FramePacket packet(pool, uploads);
        packet.push<PresentCommand>();
        auto broken = packet.push<UpdateBufferCommand>();
        packet.push<PresentCommand>();
        if (kind == 0)
            broken->header.type = CommandTypes::size;
        else
            broken->header.size = kind == 1 ? 0 : 1 << 30;
        ReplayRecorder recorder;
        packet.replay(recorder);
        CHECK(recorder.corrupt, "damage of kind " << kind << " was not noticed");
        CHECK_EQUAL(recorder.sizes.size(), std::size_t(1), "commands executed before the damage, kind " << kind);
    }
}

TEST(PoolReusesAndReturnsMemory)
{
    ChunkPool pool;
    std::atomic<std::size_t> uploads{0};
    std::vector<std::shared_ptr<ReadbackResult>> readbacks;
    FramePacket packet(pool, uploads);
    std::size_t peak = 0;
    for (int frame = 0; frame < 500; ++frame)
    {
        packet.allocateData(3 * ChunkPool::CHUNK_SIZE);
        packet.push<PresentCommand>();
        packet.recycle(readbacks);
        pool.endFrame();
        if (frame == 10)
            peak = pool.allocatedBytes();
    }
    CHECK_EQUAL(pool.allocatedBytes(), peak, "memory after 500 equal frames");
    for (int frame = 0; frame < 200; ++frame)
        pool.endFrame();
    CHECK_EQUAL(pool.allocatedBytes(), ChunkPool::CHUNK_SIZE, "memory after 200 idle frames, which is the reserve");
}

TEST(MissingMemoryIsOvercome)
{
    // Parts of the picture can be missing as long as there is no memory. Afterwards everything has to be as if nothing had happened.
    const std::size_t size = 200 * 1024;
    const std::size_t count = 4;
    int lost = 0;
    const auto run = [&](bool threaded, int allocations) {
        DeviceFixture fixture(threaded);
        auto state = fixture.newState();
        std::vector<RefPtr<Buffer>> buffers;
        for (std::size_t i = 0; i < count; ++i)
            buffers.push_back(fixture.newBuffer(size));
        auto texture = fixture.newTexture(4, 4);
        std::vector<char> content(size);
        const auto drawFrame = [&](char value) {
            fixture.commands->beginFrame();
            RenderPassDescriptor clear;
            clear.needClearColor = true;
            fixture.commands->beginRenderPass(clear);
            fixture.commands->endRenderPass();
            for (auto& buffer : buffers)
            {
                std::memset(content.data(), ++value, size);
                buffer->updateData(content.data(), size);
                lost += buffer->isContentLost();
                fixture.draw(state, buffer);
            }
            fixture.commands->endFrame();
        };

        s_allocationsLeft = allocations;
        for (int frame = 0; frame < 3; ++frame)
        {
            drawFrame(static_cast<char>(frame * 10));
            // More commands than one chunk can hold, before those that must not be lost.
            for (std::size_t i = 0; i <= ChunkPool::CHUNK_SIZE / sizeof(UpdateSamplerCommand); ++i)
                texture->updateSamplerDescriptor(SamplerDescriptor());
            buffers.erase(buffers.begin());
            buffers.push_back(fixture.newBuffer(size));
        }
        s_allocationsLeft = -1;
        drawFrame(100);
        fixture.scheduler().waitIdle();

        for (auto& buffer : buffers)
            CHECK(!buffer->isContentLost(), "a buffer has no content although there is memory again, threaded " << threaded << ", allocations " << allocations);
        CHECK_EQUAL(ModelExecutor::shared().resources.load(), static_cast<int>(count) + 1, "buffers and textures left, threaded " << threaded << ", allocations " << allocations);
        CHECK_EQUAL(ModelExecutor::shared().errors.size(), std::size_t(0), "executor errors, threaded " << threaded << ", allocations " << allocations);
        const auto& trace = ModelExecutor::shared().trace;
        CHECK(trace.size() >= count, "draws are missing in the last frame");
        return std::vector<uint64_t>(trace.end() - std::min(count, trace.size()), trace.end());
    };

    s_failedAllocations = 0;
    const auto expected = run(false, -1);
    CHECK_EQUAL(lost, 0, "updates that were lost although there is memory");
    for (bool threaded : {false, true})
        for (int allocations = 0; allocations < 14; ++allocations)
            CHECK(run(threaded, allocations) == expected, "another picture after memory was missing, threaded " << threaded << ", allocations " << allocations);
    CHECK(s_failedAllocations > 0 && lost > 0, "memory was never missing: " << s_failedAllocations << " allocations failed, " << lost << " updates were lost");
}

TEST(StaleHandlesAreRejected)
{
    ResourceTable<BufferHandle, int> table;
    BufferHandle first{1, 1}, second{1, 2};
    table.create(first) = 10;
    CHECK(table.find(first) && *table.find(first) == 10, "a created resource is found");
    table.remove(first);
    CHECK(!table.find(first), "a removed resource must not be found");
    table.create(second) = 20;
    CHECK(!table.find(first), "the old handle must not reach the resource that reuses its index");
    CHECK(table.find(second) && *table.find(second) == 20, "the new resource is found");
    CHECK(!table.find({}), "the null handle names nothing");
    CHECK(!table.find({1000, 1}), "an index that was never used names nothing");
}

// ------------------------------------------------------------------------------------------------ scheduling

TEST(FramesAheadIsLimited)
{
    for (int ahead = 0; ahead <= 1; ++ahead)
    {
        DeviceFixture fixture(true);
        CHECK(fixture.scheduler().isThreaded(), "the render thread must run for this test");
        fixture.scheduler().setMaxFramesAhead(ahead);
        ModelExecutor::shared().delaySeed = 7;
        auto state = fixture.newState();
        auto buffer = fixture.newBuffer(16);
        char data[16] = {0};
        buffer->updateData(data, sizeof(data));
        int worst = 0;
        for (int frame = 0; frame < 300; ++frame)
        {
            fixture.commands->beginFrame();
            // Every finished frame is one packet here, so the difference counts frames.
            worst = std::max(worst, frame - ModelExecutor::shared().packetsExecuted.load());
            fixture.draw(state, buffer);
            fixture.commands->endFrame();
        }
        CHECK(worst <= ahead, "with a limit of " << ahead << ", " << worst << " frames were waiting");
    }
    DeviceFixture fixture;
    CHECK(!fixture.scheduler().setMaxFramesAhead(2), "2 frames ahead is not a valid setting");
    CHECK(!fixture.scheduler().setMaxFramesAhead(-1), "-1 frames ahead is not a valid setting");
}

TEST(UploadsBeyondTheBudgetWait)
{
    DeviceFixture fixture(true);
    ModelExecutor::shared().delaySeed = 3;
    auto texture = fixture.newTexture(1024, 1024);
    const std::size_t size = 1024 * 1024 * 4;
    std::vector<uint8_t> pixels(size, 1);
    std::size_t worst = 0;
    for (int i = 0; i < 100; ++i)
    {
        texture->updateData(pixels.data(), 1024, 1024, 0);
        worst = std::max(worst, fixture.scheduler().stats().uploadBytesInFlight);
    }
    CHECK(worst <= FrameScheduler::UPLOAD_BUDGET, "in flight at most: " << worst);
    fixture.scheduler().waitIdle();
    CHECK_EQUAL(fixture.scheduler().stats().uploadBytesInFlight, std::size_t(0), "upload bytes after everything was executed");
}

TEST(SharedUploadsAreNotCopied)
{
    for (bool threaded : {false, true})
    {
        std::weak_ptr<void> observer;
        {
            DeviceFixture fixture(threaded);
            auto texture = fixture.newTexture(4, 4), copied = fixture.newTexture(4, 4);
            std::vector<uint8_t> content(4 * 4 * 4);
            for (std::size_t i = 0; i < content.size(); ++i)
                content[i] = static_cast<uint8_t>(i * 3 + 1);
            std::shared_ptr<void> pixels(std::malloc(content.size()), std::free);
            std::memcpy(pixels.get(), content.data(), content.size());
            observer = pixels;
            copied->updateData(content.data(), 4, 4, 0);
            texture->updateSharedData(pixels, 4, 4, 0);
            CHECK(threaded || pixels.use_count() == 2, "the upload holds " << pixels.use_count() - 1 << " references");
            pixels.reset();
            // The model answers with a hash of the whole texture.
            auto read = [](TextureBackend* source) {
                std::vector<uint8_t> result;
                source->getBytes(0, 0, 4, 4, false, [&](const unsigned char* data, std::size_t width, std::size_t height) {
                    if (data)
                        result.assign(data, data + width * height * 4);
                });
                return result;
            };
            const auto actual = read(texture.get()), expected = read(copied.get());
            CHECK(!actual.empty() && actual == expected, "the texture has other pixels than one made from a copy, threaded " << threaded);
            fixture.scheduler().waitIdle();
            CHECK(observer.expired(), "the pixels are still there after the upload, threaded " << threaded);
            CHECK_EQUAL(fixture.scheduler().stats().uploadBytesInFlight, std::size_t(0), "upload bytes after everything was executed");

            pixels.reset(std::malloc(content.size()), std::free);
            observer = pixels;
            std::memset(pixels.get(), 0, content.size());
            texture->updateSharedData(std::move(pixels), 4, 4, 0);
        }
        CHECK(observer.expired(), "the pixels are still there after the device is gone, threaded " << threaded);
    }
}

TEST(SuspendedSchedulerNeverBlocks)
{
    for (bool threaded : {false, true})
    {
        DeviceFixture fixture(threaded);
        auto state = fixture.newState();
        auto buffer = fixture.newBuffer(16);
        char data[16] = {0};
        buffer->updateData(data, sizeof(data));
        fixture.scheduler().suspend();
        const int before = ModelExecutor::shared().packetsExecuted;
        auto texture = fixture.newTexture(1024, 1024);
        std::vector<uint8_t> pixels(1024 * 1024 * 4, 1);
        for (int i = 0; i < 20; ++i) // More than the budget.
            texture->updateData(pixels.data(), 1024, 1024, 0);
        for (int frame = 0; frame < 5; ++frame)
        {
            fixture.commands->beginFrame();
            fixture.draw(state, buffer);
            fixture.commands->endFrame();
        }
        bool isAnswered = false;
        texture->getBytes(0, 0, 1, 1, false, [&](const unsigned char* pixel, std::size_t, std::size_t) { isAnswered = !pixel; });
        CHECK(isAnswered, "a readback while suspended has to fail instead of waiting, threaded " << threaded);
        CHECK_EQUAL(ModelExecutor::shared().packetsExecuted.load(), before, "packets executed while suspended, threaded " << threaded);
        fixture.scheduler().resume();
        fixture.scheduler().waitIdle();
        CHECK_EQUAL(ModelExecutor::shared().trace.size(), std::size_t(5), "draws executed after resuming, threaded " << threaded);
    }
}

TEST(FailedThreadStartFallsBack)
{
    DeviceFixture fixture;
    fixture.surface.allowOtherThreads = false;
    CHECK(!fixture.scheduler().startThread(), "starting must fail when the context cannot move");
    CHECK(!fixture.scheduler().isThreaded(), "there must be no render thread afterwards");
    CHECK(fixture.surface.attachedOn == fixture.surface.creator, "the context must be back on the main thread");
    auto state = fixture.newState();
    auto buffer = fixture.newBuffer(16);
    char data[16] = {0};
    buffer->updateData(data, sizeof(data));
    fixture.draw(state, buffer);
    fixture.scheduler().waitIdle();
    CHECK_EQUAL(ModelExecutor::shared().trace.size(), std::size_t(1), "draws executed after the fallback");
}

TEST(SharedMainThreadGetsItsContextBack)
{
    // On Android the view has a context of its own on the main thread. That of the window is only borrowed.
    DeviceFixture fixture;
    fixture.surface.isShared = true;
    fixture.scheduler().setSurface(&fixture.surface);
    CHECK_EQUAL(fixture.surface.detaches, 1, "the context the device was created with has to be given back");
    const auto isBalanced = [&] { return fixture.surface.attaches + 1 == fixture.surface.detaches; };
    auto state = fixture.newState();
    auto buffer = fixture.newBuffer(16);
    char data[16] = {0};
    buffer->updateData(data, sizeof(data));
    fixture.draw(state, buffer);
    fixture.scheduler().waitIdle();
    CHECK_EQUAL(ModelExecutor::shared().trace.size(), std::size_t(1), "draws executed");
    CHECK(fixture.surface.attaches > 0 && isBalanced(), fixture.surface.attaches << " attached, " << fixture.surface.detaches << " detached");

    bool isCalled = false;
    fixture.draw(state, buffer);
    fixture.scheduler().runNativeCallback([&] {
        isCalled = true;
        CHECK_EQUAL(ModelExecutor::shared().trace.size(), std::size_t(2), "what was recorded before a callback has to be drawn before it");
        CHECK(!isBalanced(), "the context has to be there in a callback");
        fixture.draw(state, buffer);
        fixture.scheduler().waitIdle(); // executes inside of the callback
        CHECK(!isBalanced(), "the context has to stay until the callback returns");
    });
    CHECK(isCalled && isBalanced(), "the context has to be given back after a callback");
}

TEST(ProgramsAreInspectedWhileSuspended)
{
    for (bool threaded : {false, true})
    {
        DeviceFixture fixture(threaded);
        auto buffer = fixture.newBuffer(16);
        char data[16] = {0};
        buffer->updateData(data, sizeof(data));
        fixture.scheduler().suspend();
        auto state = fixture.newState("created in the background");
        CHECK(state->getProgram()->isValid(), "a program has to be usable in the background, threaded " << threaded);
        CHECK(state->getProgram()->getUniformLocation("u_color"), "its parameters have to be known, threaded " << threaded);
        CHECK_EQUAL(state->getProgram()->getActiveAttributes().size(), fixture.newState("another one")->getProgram()->getActiveAttributes().size(), "attributes are listed once");
        fixture.draw(state, buffer);
        CHECK(!fixture.scheduler().waitIdle(), "nothing may be executed, threaded " << threaded);
        fixture.scheduler().resume();
        CHECK(fixture.scheduler().waitIdle(), "everything has to be executed after that, threaded " << threaded);
        CHECK_EQUAL(ModelExecutor::shared().trace.size(), std::size_t(1), "draws executed, threaded " << threaded);
        CHECK(ModelExecutor::shared().errors.empty(), "an error: " << ModelExecutor::shared().errors.front());
    }
}

TEST(LostContextIsReportedOnce)
{
    for (bool threaded : {false, true})
    {
        DeviceFixture fixture(threaded);
        fixture.scheduler().checkContext();
        CHECK(!fixture.scheduler().takeContextLoss(), "the context is still there, threaded " << threaded);
        fixture.surface.losesContext = true;
        fixture.scheduler().checkContext();
        CHECK(fixture.scheduler().takeContextLoss(), "the loss was not noticed, threaded " << threaded);
        CHECK(!fixture.scheduler().takeContextLoss(), "the loss was reported twice, threaded " << threaded);
    }
}

TEST(ReferencesMayGoAwayOnOtherThreads)
{
    for (bool threaded : {false, true})
    {
        DeviceFixture fixture(threaded);
        for (int round = 0; round < 50; ++round)
        {
            std::vector<Ref*> resources;
            for (int i = 0; i < 10; ++i)
            {
                auto buffer = fixture.device->newBuffer(16, BufferType::VERTEX, BufferUsage::DYNAMIC);
                char data[16] = {0};
                buffer->updateData(data, sizeof(data));
                resources.push_back(buffer);
                TextureDescriptor descriptor;
                descriptor.width = descriptor.height = 2;
                resources.push_back(fixture.device->newTexture(descriptor));
            }
            std::thread thread([&] {
                for (auto resource : resources)
                    resource->release();
            });
            fixture.commands->beginFrame();
            auto meanwhile = fixture.newBuffer(8);
            fixture.device->destroyPending();
            fixture.commands->endFrame();
            thread.join();
        }
        fixture.device->destroyPending();
        CHECK(fixture.device->listResources().empty(), fixture.device->listResources().size() << " kinds of resources are left, threaded " << threaded);
        fixture.scheduler().waitIdle();
        CHECK_EQUAL(ModelExecutor::shared().resources.load(), 0, "graphics objects left, threaded " << threaded);
        CHECK(ModelExecutor::shared().errors.empty(), "an error: " << ModelExecutor::shared().errors.front());
    }
}

TEST(StoppingExecutesEverything)
{
    TestSurface* surface = nullptr;
    {
        DeviceFixture fixture(true);
        surface = &fixture.surface;
        ModelExecutor::shared().delaySeed = 5;
        auto state = fixture.newState();
        auto buffer = fixture.newBuffer(16);
        char data[16] = {0};
        buffer->updateData(data, sizeof(data));
        for (int i = 0; i < 50; ++i)
        {
            fixture.draw(state, buffer);
            fixture.scheduler().flush();
        }
        fixture.draw(state, buffer); // Recorded but not submitted.
        fixture.close();
        CHECK_EQUAL(ModelExecutor::shared().trace.size(), std::size_t(51), "draws executed when the device closed");
        CHECK(surface->attachedOn == std::this_thread::get_id(), "the context returns to the main thread");
        CHECK_EQUAL(ModelExecutor::shared().errors.size(), std::size_t(0), "executor errors");
    }
}

TEST(ClosuresAreReleasedOnTheMainThread)
{
    for (bool threaded : {false, true})
    {
        int alive = 0;
        std::thread::id destroyedOn;
        {
            DeviceFixture fixture(threaded);
            {
                Tracker tracker(alive, destroyedOn);
                fixture.commands->beginRenderPass(RenderPassDescriptor());
                fixture.commands->callNative({}, {}, [tracker](const NativeRenderContext&) {});
            }
            CHECK(alive > 0, "the closure is needed until it has run");
            destroyedOn = std::thread::id();
            fixture.scheduler().waitIdle();
            CHECK_EQUAL(ModelExecutor::shared().nativeCalls, 1, "native calls");
            CHECK_EQUAL(alive, 0, "closures left after execution, threaded " << threaded);
            CHECK(destroyedOn == std::this_thread::get_id(), "the closure was destroyed on another thread");
        }
    }
}

TEST(AsyncReadbackArrivesAtFrameStart)
{
    for (bool threaded : {false, true})
    {
        DeviceFixture fixture(threaded);
        auto texture = fixture.newTexture(2, 2);
        int calls = 0;
        fixture.commands->beginFrame();
        texture->getBytesAsync(0, 0, 2, 2, false, [&](const unsigned char* pixels, std::size_t, std::size_t) { calls += pixels ? 1 : 100; });
        fixture.commands->endFrame();
        fixture.scheduler().waitIdle();
        CHECK_EQUAL(calls, 0, "calls before the next frame starts");
        for (int i = 0; i < 4; ++i)
        {
            fixture.commands->beginFrame();
            fixture.commands->endFrame();
        }
        CHECK_EQUAL(calls, 1, "calls after the next frames, threaded " << threaded);
    }
}

TEST(FailedReadbackStillCallsBack)
{
    DeviceFixture fixture;
    TextureDescriptor descriptor;
    descriptor.textureFormat = PixelFormat::NONE;
    RefPtr<TextureBackend> texture;
    texture.weakAssign(fixture.device->newTexture(descriptor));
    int calls = 0;
    std::size_t width = 1;
    texture->getBytes(0, 0, 4, 4, false, [&](const unsigned char* pixels, std::size_t w, std::size_t) {
        ++calls;
        width = w;
        CHECK(!pixels, "there is nothing to read from a texture without format");
    });
    CHECK_EQUAL(calls, 1, "calls");
    CHECK_EQUAL(width, std::size_t(0), "width of a failed read");
}

// ------------------------------------------------------------------------------------ lifetimes and threads

TEST(ObjectsMayOutliveTheDevice)
{
    RefPtr<Buffer> buffer;
    RefPtr<Texture2DBackend> texture;
    RefPtr<ProgramState> state;
    {
        DeviceFixture fixture(true);
        buffer = fixture.newBuffer(16);
        texture = fixture.newTexture(4, 4);
        state = fixture.newState();
    }
    char data[16] = {0};
    buffer->updateData(data, sizeof(data)); // No device any more: nothing to do, nothing to crash on.
    texture->updateData(reinterpret_cast<uint8_t*>(data), 2, 2, 0);
    {
        // A new device hands out the same handles; the old objects must not touch its resources.
        DeviceFixture fixture;
        auto current = fixture.newBuffer(16);
        CHECK(current->getHandle() == buffer->getHandle(), "this test needs both devices to use the same handle");
        buffer = nullptr;
        texture = nullptr;
        state = nullptr;
        current->updateData(data, sizeof(data));
        fixture.scheduler().waitIdle();
        CHECK_EQUAL(ModelExecutor::shared().errors.size(), std::size_t(0), "executor errors");
    }
}

TEST(OtherThreadsAreRejected)
{
    DeviceFixture fixture;
    auto buffer = fixture.newBuffer(16);
    char data[16] = {0};
    buffer->updateData(data, sizeof(data));
    fixture.scheduler().waitIdle();
    const int before = ModelExecutor::shared().packetsExecuted;
    std::thread([&] {
        buffer->updateData(data, sizeof(data));
        auto foreign = fixture.device->newBuffer(16, BufferType::VERTEX, BufferUsage::STATIC);
        foreign->updateData(data, sizeof(data));
        foreign->release();
    }).join();
    CHECK(fixture.scheduler().packet().isEmpty(), "another thread recorded into the main thread's packet");
    fixture.scheduler().waitIdle();
    CHECK_EQUAL(ModelExecutor::shared().packetsExecuted.load(), before, "packets executed");
}

// ------------------------------------------------------------------------------------ programs and uniforms

TEST(BrokenProgramIsReportedOnce)
{
    DeviceFixture fixture(true);
    auto program = fixture.device->newProgram("broken", "fragment");
    CHECK(!program->isValid(), "a program that failed to compile is not valid");
    CHECK_EQUAL(program->getAttributeLocation("a_position"), -1, "attribute of a broken program");
    CHECK_EQUAL(program->getUniformBufferSize(ShaderStage::VERTEX), std::size_t(0), "uniform bytes of a broken program");
    RefPtr<ProgramState> state;
    state.weakAssign(new ProgramState(program));
    program->release();
    auto buffer = fixture.newBuffer(16);
    char data[16] = {0};
    buffer->updateData(data, sizeof(data));
    fixture.draw(state, buffer);
    fixture.scheduler().waitIdle();
}

TEST(UniformsOutOfRangeAreRejected)
{
    DeviceFixture fixture;
    auto state = fixture.newState();
    char* values = nullptr;
    std::size_t size = 0;
    state->getVertexUniformBuffer(&values, size);
    CHECK_EQUAL(size, ModelExecutor::UNIFORM_BYTES, "size of the uniform buffer");
    std::vector<char> big(size + 64, 0x55);
#if COCOS2D_DEBUG == 0
    // Debug builds stop at the assertion instead.
    state->setUniform(state->getUniformLocation("u_color"), big.data(), size - 63);
    bool untouched = true;
    for (std::size_t i = 0; i < size; ++i)
        untouched = untouched && values[i] == 0;
    CHECK(untouched, "data that does not fit must not be written in part");
#endif
    state->setUniform(state->getUniformLocation("u_color"), big.data(), 16);
    CHECK_EQUAL(static_cast<int>(values[79]), 0x55, "last byte of a value that fits");
    CHECK_EQUAL(static_cast<int>(values[80]), 0, "byte behind a value that fits");
}

TEST(Vec3ArraysAreConvertedElementByElement)
{
    ModelExecutor::reset();
    DeviceFixture fixture;
    ModelExecutor::shared().separateStages = true;
    auto state = fixture.newState();
    CHECK(state->getProgram()->hasSeparateStages(), "the program must look like a Metal program");
    const float lights[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    state->setUniform(state->getUniformLocation("u_lights"), lights, sizeof(lights));
    char* buffer = nullptr;
    std::size_t size = 0;
    state->getFragmentUniformBuffer(&buffer, size);
    CHECK_EQUAL(size, std::size_t(64), "fragment uniform bytes");
    const float expected[16] = {1, 2, 3, 0, 4, 5, 6, 0, 7, 8, 9, 0, 0, 0, 0, 0};
    const auto actual = reinterpret_cast<const float*>(buffer);
    for (int i = 0; i < 16; ++i)
        CHECK_EQUAL(actual[i], expected[i], "component " << i << " of the converted array");
}

TEST(TextureInfoAssignmentDoesNotLeak)
{
    DeviceFixture fixture;
    auto first = fixture.newTexture(2, 2), second = fixture.newTexture(2, 2);
    {
        TextureInfo target({0}, {first.get()});
        TextureInfo source({0}, {second.get()});
        CHECK_EQUAL(first->getReferenceCount(), 2u, "references to the first texture before the assignment");
        target = source;
        CHECK_EQUAL(first->getReferenceCount(), 1u, "references to the replaced texture");
        CHECK_EQUAL(second->getReferenceCount(), 3u, "references to the assigned texture");
        target = target;
        CHECK_EQUAL(second->getReferenceCount(), 3u, "references after assigning to itself");
    }
    CHECK_EQUAL(second->getReferenceCount(), 1u, "references after both infos are gone");
}

TEST(SettingTheSameTextureAgainKeepsIt)
{
    DeviceFixture fixture;
    auto state = fixture.newState();
    auto texture = fixture.newTexture(2, 2);
    auto raw = texture.get();
    const auto location = state->getUniformLocation("u_texture");
    state->setTexture(location, 0, raw);
    texture = nullptr; // The state now holds the only reference.
    state->setTexture(location, 0, raw);
    state->setTexture(location, 1, raw);
    state->setTextureArray(location, {0}, {raw});
    CHECK_EQUAL(raw->getReferenceCount(), 1u, "references held by the state");
}

TEST(UnchangedStateIsRecordedOnce)
{
    DeviceFixture fixture;
    auto state = fixture.newState();
    auto buffer = fixture.newBuffer(16);
    char data[16] = {0};
    buffer->updateData(data, sizeof(data));
    fixture.draw(state, buffer);
    const auto before = fixture.scheduler().packet().usedBytes();
    for (int i = 0; i < 100; ++i)
        fixture.draw(state, buffer);
    const auto perDraw = (fixture.scheduler().packet().usedBytes() - before) / 100;
    CHECK(perDraw <= sizeof(DrawCommand) + 16, "a repeated draw takes " << perDraw << " bytes");
}

TEST(TransparentPassesAreMerged)
{
    DeviceFixture fixture;
    auto state = fixture.newState();
    auto buffer = fixture.newBuffer(16);
    auto target = fixture.newTexture(4, 4);
    char data[16] = {0};
    buffer->updateData(data, sizeof(data));
    RenderPassDescriptor window, offscreen;
    offscreen.colorAttachmentsTexture[0] = target.get();
    // Announcing passes without drawing must not switch the render target back and forth.
    for (int i = 0; i < 10; ++i)
    {
        fixture.commands->beginRenderPass(offscreen);
        fixture.commands->endRenderPass();
        fixture.commands->beginRenderPass(window);
        fixture.commands->endRenderPass();
    }
    fixture.draw(state, buffer);
    fixture.draw(state, buffer);
    PassCounter counter;
    fixture.scheduler().packet().replay(counter);
    CHECK_EQUAL(counter.passes, 1, "render passes for two draws to the same target");
}
