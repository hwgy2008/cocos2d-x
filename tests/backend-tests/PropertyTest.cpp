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

#include <cstring>
#include <random>

using namespace cocos2d;
using namespace cocos2d::backend;

/*
 * Property: whatever the main thread does and however packets are cut and executed, the executor produces the
 * result of performing every operation at the moment it was requested.
 *
 * The expected result comes from Reference below. It is written against the documented behaviour of the public
 * classes, keeps its own copy of all data, and shares no code with the backend.
 */
namespace {

struct Scenario
{
    unsigned int seed = 1;
    int operations = 3000;
    bool threaded = false;
    int framesAhead = 1;
    unsigned int executorDelay = 0;
    ModelExecutor::Fault fault = ModelExecutor::Fault::NONE;
    int faultPosition = 0;
};

class ModelSurface final : public SurfaceHost
{
public:
    bool attachToThread() override { return true; }
    void detachFromThread() override {}
    bool present() override
    {
        return true;
    }
};

struct RefTexture
{
    RefPtr<Texture2DBackend> object;
    uint32_t width = 0, height = 0;
    std::vector<unsigned char> content;
    bool defined = false; ///< Content that was never written reads as zero.
    uint64_t drawn = 0;
    uint64_t hash() const { return Hash().bytes(content.data(), content.size()).add(drawn).value(); }
};

struct RefBuffer
{
    RefPtr<Buffer> object;
    BufferType type = BufferType::VERTEX;
    std::size_t capacity = 0;
    std::vector<unsigned char> content;
};

struct RefState
{
    RefPtr<ProgramState> object;
    uint64_t program = 0;
    std::size_t stride = 0;
    std::vector<unsigned char> uniforms;
    std::map<int, std::pair<uint32_t, int>> textures; ///< Location to slot and index in _textures, -1 for none.
};

class Reference
{
public:
    explicit Reference(const Scenario& scenario)
    : _scenario(scenario)
    , _random(scenario.seed)
    {
        ModelExecutor::reset();
        auto& shared = ModelExecutor::shared();
        shared.delaySeed = scenario.executorDelay;
        shared.fault = scenario.fault;
        shared.faultPosition = scenario.faultPosition;
        setRenderExecutorFactory([](ExecutorReports& reports) -> std::unique_ptr<RenderExecutor> { return std::make_unique<ModelExecutor>(reports); });
        _device = Device::getInstance();
        _commands = _device->newCommandBuffer();
        _device->scheduler().setSurface(&_surface);
        if (scenario.threaded)
            _device->scheduler().startThread();
        _device->scheduler().setMaxFramesAhead(scenario.framesAhead);
        for (int i = 0; i < 3; ++i)
        {
            createBuffer();
            createTexture();
            createState();
        }
    }

    ~Reference()
    {
        _commands->release();
        // Half of the objects outlive the device, which must be harmless.
        for (std::size_t i = 0; i < _buffers.size(); i += 2)
            _buffers[i].object = nullptr;
        Device::destroyInstance();
        _states.clear();
        _textures.clear();
        _buffers.clear();
        setRenderExecutorFactory(nullptr);
    }

    void run()
    {
        _commands->beginFrame();
        for (int i = 0; i < _scenario.operations; ++i)
            step();
        _commands->endFrame();
        _device->scheduler().waitIdle();
        for (int i = 0; i < 3; ++i)
        {
            _commands->beginFrame();
            _commands->endFrame();
        }
    }

    std::vector<uint64_t> expected;
    int readbacks = 0, readbacksDelivered = 0, wrongReadbacks = 0, wrongThreads = 0;
    int nativeCalls = 0;

private:
    int pick(int count) { return static_cast<int>(_random() % static_cast<unsigned int>(count)); }

    std::vector<unsigned char> randomBytes(std::size_t size)
    {
        std::vector<unsigned char> bytes(size);
        for (auto& byte : bytes)
            byte = static_cast<unsigned char>(_random());
        return bytes;
    }

    void createBuffer()
    {
        RefBuffer buffer;
        buffer.type = pick(2) ? BufferType::VERTEX : BufferType::INDEX;
        // Around and beyond the size up to which data shares the packet's memory.
        buffer.capacity = pick(40) == 0 ? 300 * 1024 : 16 + pick(256);
        buffer.object.weakAssign(_device->newBuffer(buffer.capacity, buffer.type, pick(2) ? BufferUsage::STATIC : BufferUsage::DYNAMIC));
        _buffers.push_back(buffer);
        updateBuffer(_buffers.back());
    }

    void updateBuffer(RefBuffer& buffer)
    {
        const std::size_t size = 1 + pick(static_cast<int>(buffer.capacity));
        auto data = randomBytes(size);
        buffer.content = data;
        if (pick(3) == 0)
        {
            if (auto memory = buffer.object->replaceData(size))
                memcpy(memory, data.data(), size);
        }
        else
        {
            buffer.object->updateData(data.data(), size);
        }
        memset(data.data(), 0xEE, size); // The caller owns its memory again.
    }

    void createTexture()
    {
        RefTexture texture;
        texture.width = 1 + pick(8);
        texture.height = 1 + pick(8);
        TextureDescriptor descriptor;
        descriptor.width = texture.width;
        descriptor.height = texture.height;
        descriptor.textureUsage = pick(2) ? TextureUsage::RENDER_TARGET : TextureUsage::READ;
        texture.object.weakAssign(static_cast<Texture2DBackend*>(_device->newTexture(descriptor)));
        texture.content.assign(std::size_t(texture.width) * texture.height * 4, 0);
        _textures.push_back(texture);
        if (pick(2))
            updateTexture(_textures.back());
    }

    void updateTexture(RefTexture& texture)
    {
        const int kind = pick(3);
        if (kind == 0)
        {
            texture.content = randomBytes(texture.content.size());
            auto copy = texture.content;
            texture.object->updateData(copy.data(), texture.width, texture.height, 0);
            memset(copy.data(), 0xEE, copy.size());
        }
        else if (kind == 1)
        {
            texture.content = randomBytes(texture.content.size());
            std::shared_ptr<void> shared(malloc(texture.content.size()), free);
            memcpy(shared.get(), texture.content.data(), texture.content.size());
            texture.object->updateSharedData(std::move(shared), texture.width, texture.height, 0);
        }
        else
        {
            const uint32_t x = pick(texture.width), y = pick(texture.height);
            const uint32_t width = 1 + pick(texture.width - x), height = 1 + pick(texture.height - y);
            auto part = randomBytes(std::size_t(width) * height * 4);
            for (uint32_t row = 0; row < height; ++row)
                memcpy(&texture.content[((y + row) * texture.width + x) * 4], &part[row * width * 4], width * 4);
            texture.object->updateSubData(x, y, width, height, 0, part.data());
            memset(part.data(), 0xEE, part.size());
        }
    }

    void createState()
    {
        const std::string source = "program " + std::to_string(pick(5));
        const std::string fragment = "fragment";
        auto program = _device->newProgram(source, fragment);
        RefState state;
        state.object.weakAssign(new ProgramState(program));
        program->release();
        state.program = Hash().bytes(source.data(), source.size()).bytes(fragment.data(), fragment.size()).value();
        state.uniforms.assign(ModelExecutor::UNIFORM_BYTES, 0);
        state.stride = 12 + 4 * pick(4);
        state.object->getVertexLayout()->setAttribute("a_position", 0, VertexFormat::FLOAT3, 0, false);
        state.object->getVertexLayout()->setLayout(state.stride);
        _states.push_back(state);
    }

    void changeState(RefState& state)
    {
        const int kind = pick(4);
        if (kind == 0)
        {
            auto value = randomBytes(64);
            memcpy(state.uniforms.data(), value.data(), 64);
            state.object->setUniform(state.object->getUniformLocation("u_MVPMatrix"), value.data(), 64);
        }
        else if (kind == 1)
        {
            auto value = randomBytes(16);
            memcpy(state.uniforms.data() + 64, value.data(), 16);
            state.object->setUniform(state.object->getUniformLocation("u_color"), value.data(), 16);
        }
        else if (kind == 2)
        {
            const char* names[] = {"u_texture", "u_texture1"};
            const int which = pick(2), texture = pick(static_cast<int>(_textures.size()));
            const auto location = state.object->getUniformLocation(names[which]);
            state.object->setTexture(location, which, _textures[texture].object);
            state.textures[location.location[0]] = {which, texture};
        }
        else
        {
            state.object.weakAssign(state.object->clone());
        }
    }

    uint64_t& target() { return _target < 0 ? _window : _textures[_target].drawn; }

    RenderPassDescriptor pass() const
    {
        RenderPassDescriptor descriptor;
        descriptor.colorAttachmentsTexture[0] = _target < 0 ? nullptr : _textures[_target].object.get();
        return descriptor;
    }

    void clear()
    {
        auto descriptor = pass();
        descriptor.needClearColor = true;
        float color[4];
        for (int i = 0; i < 4; ++i)
            descriptor.clearColorValue[i] = color[i] = pick(256) / 255.0f;
        _commands->beginRenderPass(descriptor);
        _commands->endRenderPass();
        target() = Hash().add(1).bytes(color, sizeof(color)).value();
        expected.push_back(target());
    }

    void draw()
    {
        auto& state = _states[pick(static_cast<int>(_states.size()))];
        const RefBuffer* vertices = nullptr;
        const RefBuffer* indices = nullptr;
        for (const auto& buffer : _buffers)
            (buffer.type == BufferType::VERTEX ? vertices : indices) = &buffer;
        if (!vertices)
            return;
        const bool indexed = indices && pick(2);

        BlendDescriptor blend;
        blend.blendEnabled = pick(2) != 0;
        blend.sourceRGBBlendFactor = pick(2) ? BlendFactor::ONE : BlendFactor::SRC_ALPHA;
        DepthStencilDescriptor depth;
        depth.depthTestEnabled = pick(2) != 0;
        const int x = pick(4), width = 1 + pick(3), scissorX = pick(3);
        const bool scissor = pick(2) != 0;
        const auto cull = pick(2) ? CullMode::BACK : CullMode::NONE;
        const unsigned int reference = pick(3);
        const std::size_t start = pick(4), count = 1 + pick(9);

        _commands->beginRenderPass(pass());
        _commands->setViewport(x, 0, width, 7);
        _commands->setScissorRect(scissor, static_cast<float>(scissorX), 0, 5, 5);
        _commands->setCullMode(cull);
        _commands->setBlend(blend);
        _commands->setDepthStencil(&depth);
        _commands->setStencilReferenceValue(reference);
        _commands->setVertexBuffer(vertices->object);
        _commands->setProgramState(state.object);
        if (indexed)
        {
            _commands->setIndexBuffer(indices->object);
            _commands->drawElements(PrimitiveType::TRIANGLE, IndexFormat::U_SHORT, count, start);
        }
        else
        {
            _commands->drawArrays(PrimitiveType::TRIANGLE, start, count);
        }
        _commands->endRenderPass();

        Hash hash;
        hash.add(state.program).bytes(vertices->content.data(), vertices->content.size());
        if (indexed)
            hash.bytes(indices->content.data(), indices->content.size());
        hash.bytes(state.uniforms.data(), state.uniforms.size());
        for (const auto& item : state.textures)
            hash.add(item.first).add(item.second.first).add(_textures[item.second.second].hash());
        hash.add(x).add(width).add(scissor).add(scissor ? scissorX : 0);
        hash.add(cull).add(blend.blendEnabled).add(blend.sourceRGBBlendFactor).add(depth.depthTestEnabled).add(reference);
        hash.add(PrimitiveType::TRIANGLE).add(indexed ? 1 : 0).add(start).add(count).add(state.stride);
        target() = Hash().add(target()).add(hash.value()).value();
        expected.push_back(target());
    }

    void read()
    {
        auto& texture = _textures[pick(static_cast<int>(_textures.size()))];
        const uint64_t value = texture.hash();
        const auto mainThread = std::this_thread::get_id();
        ++readbacks;
        auto callback = [this, value, mainThread](const unsigned char* pixels, std::size_t width, std::size_t height) {
            ++readbacksDelivered;
            if (!pixels || width != 2 || height != 1 || memcmp(pixels, &value, sizeof(value)) != 0)
                ++wrongReadbacks;
            if (std::this_thread::get_id() != mainThread)
                ++wrongThreads;
        };
        if (pick(4) == 0)
        {
            const int before = readbacksDelivered;
            texture.object->getBytes(0, 0, 2, 1, false, callback);
            if (readbacksDelivered == before)
                ++wrongReadbacks; // A synchronous read answers before it returns.
        }
        else
        {
            texture.object->getBytesAsync(0, 0, 2, 1, false, callback);
        }
    }

    void replaceSomething()
    {
        // Released objects may still be used by commands that were not executed yet.
        const int kind = pick(3);
        if (kind == 0)
        {
            _buffers.erase(_buffers.begin() + pick(static_cast<int>(_buffers.size())));
            createBuffer();
        }
        else if (kind == 1)
        {
            // Textures keep their position because program states refer to it.
            auto& old = _textures[pick(static_cast<int>(_textures.size()))];
            const int index = static_cast<int>(&old - _textures.data());
            if (index == _target)
                _target = -1;
            createTexture();
            const auto created = _textures.back();
            for (auto& state : _states)
            {
                for (auto& item : state.textures)
                {
                    if (item.second.second != index)
                        continue;
                    UniformLocation location;
                    location.location[0] = item.first;
                    state.object->setTexture(location, item.second.first, created.object);
                }
            }
            _textures[index] = created;
            _textures.pop_back();
        }
        else
        {
            const int index = pick(static_cast<int>(_states.size()));
            createState();
            _states[index] = _states.back();
            _states.pop_back();
        }
    }

    void step()
    {
        const int kind = pick(100);
        if (kind < 45)
            draw();
        else if (kind < 60)
            changeState(_states[pick(static_cast<int>(_states.size()))]);
        else if (kind < 70)
            updateBuffer(_buffers[pick(static_cast<int>(_buffers.size()))]);
        else if (kind < 76)
            updateTexture(_textures[pick(static_cast<int>(_textures.size()))]);
        else if (kind < 82)
            _target = pick(static_cast<int>(_textures.size()) + 1) - 1;
        else if (kind < 85)
            clear();
        else if (kind < 88)
            read();
        else if (kind < 93)
            replaceSomething();
        else if (kind < 95)
            _device->scheduler().flush();
        else if (kind < 96)
            callNative();
        else
        {
            _commands->endFrame();
            _commands->beginFrame();
        }
    }

    void callNative()
    {
        ++nativeCalls;
        _commands->beginRenderPass(pass());
        _commands->callNative({_textures[0].object.get()}, {}, [](const NativeRenderContext&) {});
        expected.push_back(Hash().add(2).value());
    }

    const Scenario _scenario;
    std::mt19937 _random;
    ModelSurface _surface;
    Device* _device = nullptr;
    CommandBuffer* _commands = nullptr;
    std::vector<RefBuffer> _buffers;
    std::vector<RefTexture> _textures;
    std::vector<RefState> _states;
    int _target = -1;
    uint64_t _window = 0;
};

/** Returns the index of the first difference, -1 when both are equal. */
int compare(const std::vector<uint64_t>& expected, const std::vector<uint64_t>& actual)
{
    const auto common = std::min(expected.size(), actual.size());
    for (std::size_t i = 0; i < common; ++i)
        if (expected[i] != actual[i])
            return static_cast<int>(i);
    return expected.size() == actual.size() ? -1 : static_cast<int>(common);
}

std::string describe(const Scenario& scenario)
{
    std::ostringstream text;
    text << "seed " << scenario.seed << (scenario.threaded ? ", threaded" : ", inline") << ", frames ahead " << scenario.framesAhead
         << (scenario.executorDelay ? ", delayed executor" : "");
    return text.str();
}

void checkScenario(const Scenario& scenario)
{
    Reference reference(scenario);
    reference.run();
    const auto& shared = ModelExecutor::shared();
    const auto name = describe(scenario);
    CHECK(reference.expected.size() > 100, "the scenario draws too little to prove anything: " << name << ", " << reference.expected.size() << " results");
    CHECK_EQUAL(shared.trace.size(), reference.expected.size(), "number of results, " << name);
    CHECK_EQUAL(compare(reference.expected, shared.trace), -1, "first wrong result, " << name);
    CHECK_EQUAL(shared.errors.size(), std::size_t(0), "executor errors, first: " << (shared.errors.empty() ? "" : shared.errors[0]) << ", " << name);
    CHECK_EQUAL(reference.readbacksDelivered, reference.readbacks, "every readback calls back exactly once, " << name);
    CHECK_EQUAL(reference.wrongReadbacks, 0, "readbacks with the wrong content, " << name);
    CHECK_EQUAL(reference.wrongThreads, 0, "readbacks delivered outside the main thread, " << name);
    CHECK_EQUAL(shared.nativeCalls, reference.nativeCalls, "native calls, " << name);
    CHECK_EQUAL(shared.threads.size(), std::size_t(scenario.threaded ? 1 : 1), "threads that executed packets, " << name);
    CHECK_EQUAL(shared.threads.count(std::this_thread::get_id()), std::size_t(scenario.threaded ? 0 : 1), "packets executed on the main thread, " << name);
}

} // namespace

TEST(ExecutionMatchesRequestOrder)
{
    for (unsigned int seed = 1; seed <= 40; ++seed)
    {
        for (int mode = 0; mode < 4; ++mode)
        {
            Scenario scenario;
            scenario.seed = seed;
            scenario.threaded = mode != 0;
            scenario.framesAhead = mode == 1 ? 0 : 1;
            scenario.executorDelay = mode == 3 ? seed : 0;
            scenario.operations = mode == 3 ? 800 : 3000;
            checkScenario(scenario);
        }
    }
}

TEST(PropertyTestNoticesMistakes)
{
    using Fault = ModelExecutor::Fault;
    const std::pair<Fault, const char*> faults[] = {{Fault::SWAP_COMMANDS, "swapped commands"}, {Fault::DROP_UPDATE, "a lost update"},
        {Fault::STALE_UNIFORMS, "stale uniforms"}, {Fault::SKIP_COMMAND, "a lost draw"}};
    for (const auto& fault : faults)
    {
        int happened = 0, noticed = 0;
        for (unsigned int seed = 1; seed <= 20; ++seed)
        {
            Scenario scenario;
            scenario.seed = seed;
            scenario.fault = fault.first;
            scenario.faultPosition = 200 + static_cast<int>(seed) * 37;
            Reference reference(scenario);
            reference.run();
            if (!ModelExecutor::shared().faultHappened)
                continue;
            ++happened;
            if (compare(reference.expected, ModelExecutor::shared().trace) != -1)
                ++noticed;
        }
        printf("    %s: happened in %d runs, noticed in %d\n", fault.second, happened, noticed);
        CHECK(happened > 10, fault.second << " happened in " << happened << " of 20 runs only");
        // A lost or late update has no effect when nothing uses the data before it is replaced.
        CHECK(noticed * 2 > happened, fault.second << " noticed in " << noticed << " of " << happened << " runs");
    }
}
