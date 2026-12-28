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

#include "TestSupport.h"
#include "renderer/backend/executor/CommonExecutor.h"

#include <random>
#include <set>

using namespace cocos2d::backend;

// The rules every graphics API follows, tested without one: a backend that only writes down what it is asked to do.

namespace {

struct Recorded : CommonTraits
{
};
struct RecordedLikeOpenGL : CommonTraits
{
    static constexpr bool ALLOWS_FEEDBACK = true;
};
struct RecordedLikeMetal : CommonTraits
{
    static constexpr bool REPEATS_ANY_SIZE = true;
    static constexpr bool CLEARS_INSIDE_PASSES = false;
};
struct RecordedLikeVulkan : CommonTraits
{
    static constexpr bool RUNS_NATIVE_CALLS = false;
};

/** What a mistake in the common part would look like. A test that still passes with one of them would not notice the real thing. */
struct Observed
{
    std::string calls;            ///< Since the last look.
    std::set<uint32_t> alive[3];  ///< Buffers, textures and programs the backend holds, by an id of its own.
    int released = 0;
    bool isUsable = true;
    bool canPrepare = true, canOpen = true, canUpdate = true;
    int opensUntilFailure = -1;   ///< One pass after so many others cannot be opened.
    bool showsSameImages = false; ///< Whether calls contain which draws have the same textures as the one before.
    bool submitsUpdates = false; ///< Sends work to the GPU after every update of a buffer.
    uint64_t submission = 1;
    int invalid = 0; ///< Calls with something that does not exist or does not fit.
};

template <typename Kind>
struct RecordedTypes
{
    struct Buffer : CommonBuffer
    {
        uint32_t id = 0;
        std::vector<uint8_t> content;
    };
    struct Texture : CommonTexture
    {
        uint32_t id = 0;
    };
    struct Program : CommonProgram
    {
        uint32_t id = 0;
    };
    using Traits = Kind;
};

template <typename Kind>
class RecordingExecutor final : public CommonExecutor<RecordingExecutor<Kind>, RecordedTypes<Kind>>
{
public:
    using Base = CommonExecutor<RecordingExecutor<Kind>, RecordedTypes<Kind>>;
    using typename Base::Buffer;
    using typename Base::Program;
    using typename Base::Texture;
    using ResolvedDraw = typename Base::ResolvedDraw;

    RecordingExecutor(ExecutorReports& reports, Observed& observed)
    : Base(reports)
    , _observed(observed)
    {
        _black[0].id = 900;
        _black[1].id = 901;
        _black[1].type = TextureType::TEXTURE_CUBE;
    }

    const DeviceCaps& caps() const override { return _caps; }
    void execute(FramePacket& packet) override
    {
        this->replay(packet);
        this->endPass(PassEnd::NEW_PASS);
    }
    /** The program says itself what it has: "2d cube 2d:2 vertices" */
    bool inspectProgram(const ProgramSource& source, ProgramReflection& reflection) override
    {
        reflection.linked = source.vertex != "broken";
        reflection.log = "a program is broken";
        reflection.vertexUniformBytes = 16;
        if (source.vertex.find("vertices") != std::string::npos)
        {
            AttributeBindInfo attribute;
            attribute.attributeName = "a_position";
            attribute.location = 0;
            reflection.attributes.push_back(attribute);
        }
        AttributeBindInfo builtin;
        builtin.attributeName = "gl_VertexID";
        builtin.location = -1;
        reflection.attributes.push_back(builtin);
        return true;
    }
    using Base::execute;
    using Base::forgetResources;

    std::string content(BufferHandle handle)
    {
        auto buffer = this->_buffers.find(handle);
        return buffer ? std::string(buffer->content.begin(), buffer->content.end()) : "none";
    }
    void loseDevice()
    {
        this->_buffers.forEach([this](Buffer& buffer) { _observed.alive[0].erase(buffer.id); });
        this->_textures.forEach([this](Texture& texture) { _observed.alive[1].erase(texture.id); });
        this->_programs.forEach([this](Program& program) { _observed.alive[2].erase(program.id); });
        forgetResources();
    }

private:
    friend Base;

    void log(const std::string& text) { _observed.calls += (_observed.calls.empty() ? "" : "; ") + text; }
    uint32_t add(int kind)
    {
        _observed.alive[kind].insert(++_lastId);
        return _lastId;
    }
    void check(bool condition) { _observed.invalid += !condition; }

    bool isUsable() const { return _observed.isUsable; }
    uint64_t submission() const { return _observed.submission; }

    void createBuffer(Buffer& buffer, const CreateBufferCommand&) { buffer.id = add(0); }
    bool updateBuffer(Buffer& buffer, const UpdateBufferCommand& command)
    {
        if (!_observed.canUpdate)
            return false;
        _observed.submission += _observed.submitsUpdates;
        auto data = static_cast<const uint8_t*>(command.data);
        if (command.replaceAll)
            buffer.content.assign(data, data + command.size);
        else
            std::copy(data, data + command.size, buffer.content.begin() + command.offset);
        return true;
    }
    void releaseBuffer(BufferHandle, Buffer& buffer)
    {
        check(_observed.alive[0].erase(buffer.id) == 1);
        ++_observed.released;
    }

    void defineTexture(TextureHandle handle, Texture& texture, const CommonTexture&, bool isNew)
    {
        check(isNew == !texture.id);
        texture.id = handle.index;
        _observed.alive[1].insert(texture.id);
        const auto wrap = texture.sampler.sAddressMode == SamplerAddressMode::REPEAT ? " repeated" : "";
        log("define " + std::to_string(texture.width) + "x" + std::to_string(texture.height) + wrap);
    }
    void uploadTexture(Texture& texture, const UploadTextureCommand& command)
    {
        const auto width = rules::levelSize(texture.width, command.level), height = rules::levelSize(texture.height, command.level);
        check(command.face < texture.faces() && command.x + uint64_t(command.width) <= width && command.y + uint64_t(command.height) <= height);
        check(!command.data || command.size >= rules::imageBytes(texture.format, command.width, command.height));
        check(!_isOpen || !this->passes().attachments().contains(_openTarget.color) || _openTexture != &texture);
        log("upload " + std::to_string(command.width) + "x" + std::to_string(command.height));
    }
    void applySampler(Texture&) { log("sampler"); }
    void generateMipmaps(Texture&) { log("mipmaps"); }
    void releaseTexture(TextureHandle, Texture& texture)
    {
        check(_observed.alive[1].erase(texture.id) == 1);
        ++_observed.released;
    }

    bool createProgram(Program& program, const ProgramSource& source, ProgramReflection& reflection)
    {
        if (!reflection.linked)
            inspectProgram(source, reflection);
        if (!reflection.linked)
        {
            this->error(reflection.log);
            return false;
        }
        std::istringstream words(source.vertex);
        int32_t location = 0;
        for (std::string word; words >> word; )
        {
            const auto colon = word.find(':');
            if (word.compare(0, 2, "2d") == 0 || word.compare(0, 4, "cube") == 0)
                program.addSampler(ShaderStage::FRAGMENT, location++, colon == std::string::npos ? 1 : std::stoi(word.substr(colon + 1)), word[0] == 'c');
        }
        program.id = add(2);
        return true;
    }
    void releaseProgram(ProgramHandle, Program& program)
    {
        if (program.id)
            check(_observed.alive[2].erase(program.id) == 1);
        ++_observed.released;
    }

    bool canBeTarget(const Texture&) const { return true; }
    bool beginPass(const PassTarget& target, Texture* color, Texture* depthStencil, const PassClear& clear)
    {
        check(!_isOpen);
        check(target.isWindow == (!color && !depthStencil));
        if (!_observed.canOpen || _observed.opensUntilFailure-- == 0)
            return false;
        _isOpen = true;
        _openTarget = target;
        _openTexture = color;
        log(std::string("begin ") + (target.isWindow ? "window" : color ? "color" + std::to_string(target.color.index) : "nothing") + (depthStencil ? "+depth" + std::to_string((target.depth.isValid() ? target.depth : target.stencil).index) : "") + describe(clear));
        return true;
    }
    static std::string describe(const PassClear& clear)
    {
        return clear.any() ? std::string(" clear") + (clear.color ? " color" + std::to_string(static_cast<int>(clear.colorValue[0])) : "") + (clear.depth ? " depth" : "") + (clear.stencil ? " stencil" + std::to_string(clear.stencilValue) : "") : "";
    }
    void clearInPass(const PassClear& clear)
    {
        check(_isOpen && Kind::CLEARS_INSIDE_PASSES);
        log("inside:" + describe(clear));
    }
    void finishPass(PassEnd reason)
    {
        check(_isOpen);
        _isOpen = false;
        log(reason == PassEnd::FRAME ? "end frame" : "end");
    }

    bool prepareTexture(Texture&) { return _observed.canPrepare; }
    Texture& placeholder(bool isCube) { return _black[isCube ? 1 : 0]; }
    void draw(const ResolvedDraw& draw)
    {
        check(_isOpen && draw.count > 0);
        check(_targetId != this->passes().targetId() || _target == draw.target); // Executors remember what they set for it.
        _targetId = this->passes().targetId();
        _target = draw.target;
        if (draw.indexBuffer)
            check(draw.command.start + uint64_t(draw.count) * rules::indexBytes(draw.command.indexFormat) <= draw.indexBuffer->content.size());
        else if (draw.command.layout)
            check((draw.command.start + uint64_t(draw.count) - 1) * draw.command.layout->stride + rules::vertexBytes(*draw.command.layout) <= draw.vertexBuffer.content.size());
        const auto isSame = [](const auto& a, const auto& b) { return a.texture == b.texture && a.unit == b.unit; };
        check(!draw.hasSameImages || std::equal(draw.images.begin(), draw.images.end(), _images.begin(), _images.end(), isSame)); // Backends skip them then.
        if (!draw.images.empty())
            _images.assign(draw.images.begin(), draw.images.end());
        std::set<uint32_t> units;
        std::string text = "draw " + std::to_string(draw.count);
        for (const auto& image : draw.images)
        {
            const uint32_t id = image.texture->id;
            check(id >= 900 || _observed.alive[1].count(id));
            text += " " + (id >= 900 ? std::string(id == 900 ? "black" : "blackCube") : std::to_string(id)) + "@" + std::to_string(image.unit);
            units.insert(image.unit);
        }
        if (draw.hasSameImages && _observed.showsSameImages)
            text += " same";
        if (!draw.writesColor())
            text += " noColor";
        if (draw.testsDepth())
            text += " depth";
        if (draw.testsStencil())
            text += " stencil";
        log(text);
    }

    void readTexture(Texture&, const ReadTextureCommand&) { log("read"); }
    void captureScreen(const CaptureScreenCommand&) { log("capture"); }
    void callNative(const NativeCall&, std::span<Texture* const> textures, std::span<Buffer* const> buffers)
    {
        this->openPass();
        log("native " + std::to_string(textures.size()) + " " + std::to_string(buffers.size()));
    }
    void present() { log("present"); }
    void setFrameBufferOnly(bool) {}

    Observed& _observed;
    DeviceCaps _caps;
    Texture _black[2];
    uint32_t _lastId = 0;
    bool _isOpen = false;
    PassTarget _openTarget, _target;
    std::vector<typename ResolvedDraw::Image> _images; ///< Of the last draw that had some.
    uint32_t _targetId = 0;
    const Texture* _openTexture = nullptr;
};

/** Writes commands by hand and executes them. */
template <typename Kind = Recorded>
class Scene
{
public:
    Scene()
    : executor(_reports, observed)
    , packet(_pool, uploadBytes)
    {
        layout.id = 1;
        layout.stride = 8;
        layout.attributeCount = 1;
        layout.attributes[0] = {0, VertexFormat::FLOAT2, 0, 0};
        overlapping = layout; // Every vertex reads the one after it as well.
        overlapping.id = 2;
        overlapping.attributes[0].format = VertexFormat::FLOAT4;
        vertices = buffer(BufferType::VERTEX, 24);
        indices = buffer(BufferType::INDEX, 12);
        program = createProgram("2d vertices");
        texture = filledTexture();
        target = defineTexture(16, 16, TextureUsage::RENDER_TARGET);
        upload(target, 16, 16);
        depth = defineTexture(16, 16, TextureUsage::RENDER_TARGET, PixelFormat::D24S8);
        run();
    }

    template <typename T>
    T& push() { return *packet.push<T>(); }
    template <typename H>
    H handle()
    {
        H result;
        result.index = ++_lastHandle[std::is_same_v<H, TextureHandle>];
        result.generation = 1;
        return result;
    }

    BufferHandle buffer(BufferType type, uint32_t size)
    {
        auto& create = push<CreateBufferCommand>();
        create.buffer = handle<BufferHandle>();
        create.type = type;
        const auto result = create.buffer;
        if (size)
            update(result, 0, size, true);
        return result;
    }
    UpdateBufferCommand& update(BufferHandle buffer, uint32_t offset, uint32_t size, bool replaceAll, char value = 'a')
    {
        const std::string content(size, value);
        const auto data = packet.copyData(content.data(), size);
        auto& command = push<UpdateBufferCommand>();
        command.buffer = buffer;
        command.data = data;
        command.offset = offset;
        command.size = size;
        command.payload = -1;
        command.replaceAll = replaceAll;
        return command;
    }
    TextureHandle defineTexture(uint32_t width, uint32_t height, TextureUsage usage = TextureUsage::READ, PixelFormat format = PixelFormat::RGBA8888, TextureType type = TextureType::TEXTURE_2D, TextureHandle existing = {})
    {
        auto& create = push<CreateTextureCommand>();
        create.texture = existing.isValid() ? existing : handle<TextureHandle>();
        create.type = type;
        create.format = format;
        create.usage = usage;
        create.width = width;
        create.height = height;
        return create.texture;
    }
    UploadTextureCommand& upload(TextureHandle texture, uint32_t width, uint32_t height, bool isWhole = true)
    {
        const std::vector<uint8_t> pixels(std::size_t(width) * height * 4 + 1);
        const auto data = packet.copyData(pixels.data(), pixels.size());
        auto& command = push<UploadTextureCommand>();
        command.texture = texture;
        command.data = data;
        command.size = width * height * 4;
        command.payload = -1;
        command.width = width;
        command.height = height;
        command.wholeLevel = isWhole;
        return command;
    }
    TextureHandle filledTexture(TextureType type = TextureType::TEXTURE_2D)
    {
        const auto result = defineTexture(4, 4, TextureUsage::READ, PixelFormat::RGBA8888, type);
        upload(result, 4, 4);
        return result;
    }
    void destroy(TextureHandle texture) { push<DestroyTextureCommand>().texture = texture; }
    ProgramHandle createProgram(const std::string& description, ProgramHandle existing = {})
    {
        _sources.push_back(std::make_unique<std::pair<ProgramSource, ProgramReflection>>());
        _sources.back()->first.vertex = description;
        auto& create = push<CreateProgramCommand>();
        create.program = existing.isValid() ? existing : handle<ProgramHandle>();
        create.source = &_sources.back()->first;
        create.reflection = &_sources.back()->second;
        return create.program;
    }

    BeginPassCommand& beginPass(TextureHandle color, bool isCleared = false, TextureHandle withDepth = {})
    {
        auto& pass = push<BeginPassCommand>();
        pass.color = color;
        pass.useColor = 1;
        pass.depth = pass.stencil = withDepth;
        pass.useDepth = pass.useStencil = withDepth.isValid();
        pass.clearColor = isCleared;
        return pass;
    }
    DrawState& stateOf(DrawCommand& draw) { return const_cast<DrawState&>(*draw.state); }
    TextureBinding& bindingOf(DrawCommand& draw, int index) { return const_cast<TextureBinding&>(draw.textures[index]); }
    DrawCommand& draw() { return draw(program, {texture}); }
    /** The first texture is for the first sampler and so on. */
    DrawCommand& draw(ProgramHandle program, const std::vector<TextureHandle>& textures)
    {
        auto bindings = reinterpret_cast<TextureBinding*>(packet.allocateData(sizeof(TextureBinding) * (textures.size() + 1)));
        for (uint32_t i = 0; i < textures.size(); ++i)
            bindings[i] = {textures[i], static_cast<int32_t>(i), i, 0, 1, ShaderStage::FRAGMENT};
        auto state = new (packet.allocateData(sizeof(DrawState))) DrawState{};
        state->viewportWidth = state->viewportHeight = 16;
        auto& command = push<DrawCommand>();
        command.program = program;
        command.vertexBuffer = vertices;
        command.layout = &layout;
        command.state = state;
        command.vertexUniformBytes = 16;
        command.textures = bindings;
        command.textureCount = static_cast<uint32_t>(textures.size());
        command.primitive = PrimitiveType::TRIANGLE;
        command.indexFormat = IndexFormat::U_SHORT;
        command.count = 3;
        return command;
    }

    /** Executes what was recorded and returns what the backend was asked to do. */
    std::string run()
    {
        packet.serial = ++_serial;
        executor.execute(packet);
        CHECK_EQUAL(uploadBytes.load(), 0u, "memory of updates is freed at once"); // The packet itself does it later.
        std::vector<std::shared_ptr<ReadbackResult>> finished;
        packet.recycle(finished);
        return std::exchange(observed.calls, {});
    }
    std::string errors()
    {
        std::vector<std::string> list;
        bool isLost = false;
        _reports.take(list, isLost);
        std::string text;
        for (const auto& error : list)
            text += (text.empty() ? "" : "; ") + error;
        return text;
    }

private:
    ExecutorReports _reports;
    ChunkPool _pool;
    std::vector<std::unique_ptr<std::pair<ProgramSource, ProgramReflection>>> _sources;
    uint32_t _lastHandle[2] = {}; ///< Textures have numbers of their own, which calls contain.
    uint64_t _serial = 0;

public:
    std::atomic<std::size_t> uploadBytes{0};
    Observed observed;
    RecordingExecutor<Kind> executor;
    FramePacket packet;
    VertexLayoutData layout, overlapping;
    BufferHandle vertices, indices;
    ProgramHandle program;
    TextureHandle texture, target, depth;
};

/** Checks what a scene did, that errors are not repeated, and that the backend never got anything invalid. */
template <typename Kind, typename Record>
void expect(Scene<Kind>& scene, Record&& record, const std::string& calls, const std::string& errors, const char* what)
{
    record();
    CHECK_EQUAL(scene.run(), calls, what);
    CHECK_EQUAL(scene.errors(), errors, what << ": errors");
    record();
    scene.run();
    CHECK_EQUAL(scene.errors(), std::string(), what << ": errors of the second time");
    CHECK_EQUAL(scene.observed.invalid, 0, what << ": invalid calls");
}

} // namespace

// ------------------------------------------------------------------------------------------- plain functions

TEST(RulesKnowSizes)
{
    CHECK_EQUAL(rules::imageBytes(PixelFormat::RGBA8888, 3, 5), 60u, "four bytes");
    CHECK_EQUAL(rules::imageBytes(PixelFormat::RGB888, 3, 5), 45u, "three bytes");
    CHECK_EQUAL(rules::imageBytes(PixelFormat::ETC2_RGB, 5, 1), 16u, "two blocks");
    CHECK_EQUAL(rules::imageBytes(PixelFormat::PVRTC4, 1, 1), 32u, "the smallest PVRTC image");
    CHECK_EQUAL(rules::imageBytes(PixelFormat::PVRTC2A, 32, 32), 256u, "two bits");
    CHECK_EQUAL(rules::imageBytes(PixelFormat::ASTC5x5, 11, 5), 48u, "blocks of odd size");
    CHECK_EQUAL(rules::imageBytes(PixelFormat::RGBA8888, UINT32_MAX, UINT32_MAX), uint64_t(UINT32_MAX) * UINT32_MAX * 4, "overflow of 32 bits");
    CHECK_EQUAL(rules::imageBytes(PixelFormat::NONE, 4, 4), 0u, "unknown");
    CHECK_EQUAL(rules::levelCount(8, 3), 4u, "levels");
    CHECK_EQUAL(rules::levelCount(1, 1), 1u, "one level");
    CHECK_EQUAL(rules::levelSize(5, 1), 2u, "a smaller level");
    CHECK_EQUAL(rules::levelSize(5, 40), 1u, "a level that does not exist");
    CHECK(rules::isInside(2, 2, 4) && !rules::isInside(3, 2, 4) && !rules::isInside(UINT32_MAX, 2, 4) && !rules::isInside(2, UINT32_MAX, 4) && rules::isInside(4, 0, 4), "ranges");

    VertexLayoutData layout;
    layout.stride = 16;
    layout.attributeCount = 1;
    layout.attributes[0] = {0, VertexFormat::FLOAT2, 4, 0};
    CHECK_EQUAL(rules::vertexCount(layout, 11), 0u, "no vertex");
    CHECK_EQUAL(rules::vertexCount(layout, 12), 1u, "a vertex without padding");
    CHECK_EQUAL(rules::vertexCount(layout, 44), 3u, "vertices without padding at the end");
    layout.stride = 0;
    CHECK_EQUAL(rules::vertexCount(layout, 12), UINT32_MAX, "always the same vertex");
    CHECK_EQUAL(rules::vertexCount(layout, 11), 0u, "not even that one");
}

TEST(RulesCutScissors)
{
    const auto cut = [](float x, float y, float width, float height) {
        DrawState state{};
        state.scissorEnabled = 1;
        state.scissorX = x;
        state.scissorY = y;
        state.scissorWidth = width;
        state.scissorHeight = height;
        const auto area = rules::scissorArea(state, 100, 50);
        std::ostringstream text;
        text << area.left << "," << area.bottom << " " << area.width << "x" << area.height;
        return text.str();
    };
    CHECK_EQUAL(cut(10.9f, 5, 20.9f, 10), std::string("10,5 20x10"), "whole pixels");
    CHECK_EQUAL(cut(-5, -5, 1000, 1000), std::string("0,0 100x50"), "larger than the target");
    CHECK_EQUAL(cut(-5, 0, 10, 10), std::string("0,0 5x10"), "starts outside");
    CHECK_EQUAL(cut(200, 0, 10, 10), std::string("100,0 0x10"), "outside");
    CHECK_EQUAL(cut(10, 10, -5, 10), std::string("10,10 0x10"), "negative");
    CHECK_EQUAL(cut(0, 0, INFINITY, INFINITY), std::string("0,0 100x50"), "infinite");
    CHECK_EQUAL(cut(NAN, 0, NAN, 10), std::string("0,0 0x10"), "not a number");
    CHECK_EQUAL(cut(1e30f, 0, 1e30f, 10), std::string("100,0 0x10"), "huge");
}

TEST(ErrorsAreReportedOnce)
{
    ExecutorReports reports;
    ErrorLog log(reports);
    int made = 0;
    const auto take = [&reports] {
        std::vector<std::string> errors;
        bool isLost = false;
        reports.take(errors, isLost);
        return errors;
    };
    const auto report = [&](uint32_t index) { log.report(Mistake::EMPTY_BUFFER, BufferHandle{index, 1}, [&] { ++made; return std::to_string(index); }); };
    for (int i = 0; i < 3; ++i)
    {
        report(1);
        report(2);
        log.report("text");
    }
    CHECK_EQUAL(take().size(), 3u, "every problem once");
    CHECK_EQUAL(made, 2, "texts that are not needed are not made");
    log.report(Mistake::DESTROYED_BUFFER, BufferHandle{1, 1}, [] { return std::string("another problem"); });
    log.report(Mistake::EMPTY_BUFFER, BufferHandle{1, 2}, [] { return std::string("a new buffer"); });
    CHECK_EQUAL(take().size(), 2u, "other problems and other objects");
    log.clear();
    report(1);
    CHECK_EQUAL(take().size(), 1u, "again after everything was created again");
    std::size_t total = 0;
    std::string last;
    for (uint32_t i = 10; i < 1000; ++i)
    {
        report(i);
        for (const auto& error : take())
        {
            ++total;
            last = error;
        }
    }
    CHECK_EQUAL(total, 256u, "not without end");
    CHECK(last.find("too many") != std::string::npos, "the end is announced");
}

// ----------------------------------------------------------------------------------------------- mistakes

TEST(WrongBuffersAreNotUsed)
{
    Scene<> scene;
    const auto pass = [&] { scene.beginPass(scene.target); };
    expect(scene, [&] { pass(); scene.draw(); }, "begin color2; draw 3 1@0; end", "", "nothing wrong");
    const BufferHandle missing = scene.handle<BufferHandle>();
    expect(scene, [&] { pass(); scene.draw().vertexBuffer = missing; }, "", "draw with a destroyed buffer", "a destroyed vertex buffer");
    expect(scene, [&] {
        pass();
        auto& draw = scene.draw();
        draw.indexed = 1;
        draw.indexBuffer = {77, 1}; }, "", "draw with a destroyed buffer", "a destroyed index buffer");
    const auto empty = scene.buffer(BufferType::VERTEX, 0);
    expect(scene, [&] { pass(); scene.draw().vertexBuffer = empty; }, "", "draw with a buffer that has no content", "an empty buffer");
    expect(scene, [&] { scene.update(scene.vertices, 20, 8, false, 'b'); }, "", "buffer update of 8 bytes at 20 exceeds its 24 bytes", "an update that is too large");
    CHECK_EQUAL(scene.executor.content(scene.vertices), std::string(24, 'a'), "its content");
    expect(scene, [&] { scene.update({99, 1}, 0, 8, true); }, "", "update of a destroyed buffer", "an update of nothing");

    const auto indexed = [&](uint32_t start, uint32_t count) {
        pass();
        auto& draw = scene.draw();
        draw.indexed = 1;
        draw.indexBuffer = scene.indices;
        draw.start = start;
        draw.count = count;
    };
    expect(scene, [&] { indexed(6, 3); }, "begin color2; draw 3 1@0; end", "", "the last indices");
    expect(scene, [&] { indexed(8, 3); }, "", "draw reads past the end of its index buffer", "too many indices");
    expect(scene, [&] { indexed(1, 3); }, "", "draw starts at byte 1 of its index buffer, which is inside an index", "half an index");
    expect(scene, [&] { pass(); scene.draw().count = 5; }, "begin color2; draw 3 1@0; end", "draw of vertices 0 to 5, but its buffer has 3", "too many vertices");
    const auto other = scene.buffer(BufferType::VERTEX, 24);
    expect(scene, [&] { pass(); auto& draw = scene.draw(); draw.vertexBuffer = other; draw.layout = &scene.overlapping; }, "begin color2; draw 2 1@0; end", "draw of vertices 0 to 3, but its buffer has 2", "the last vertex reads past the end");
    const auto small = scene.buffer(BufferType::VERTEX, 8);
    expect(scene, [&] {
        pass();
        auto& draw = scene.draw();
        draw.vertexBuffer = small;
        draw.start = UINT32_MAX;
        draw.count = UINT32_MAX; }, "", "draw of vertices 4294967295 to 8589934590, but its buffer has 1", "vertices far away");
}

TEST(WrongDrawsShowNothing)
{
    Scene<> scene;
    const auto pass = [&] { scene.beginPass(scene.target); };
    expect(scene, [&] { pass(); scene.draw().count = 0; }, "", "", "no vertices");
    expect(scene, [&] { pass(); scene.stateOf(scene.draw()).viewportHeight = 0; }, "", "", "no viewport");
    expect(scene, [&] { pass(); scene.draw().vertexUniformBytes = 12; }, "", "uniform data does not match the program", "too few uniforms");
    const auto fragment = scene.createProgram("vertices");
    expect(scene, [&] { pass(); scene.draw(fragment, {}).fragmentUniformBytes = 4; }, "", "uniform data does not match the program", "too many uniforms of the fragment stage");
    expect(scene, [&] { pass(); scene.draw().layout = nullptr; }, "", "draw without a vertex layout, but its program needs vertices", "no layout");
    const auto noInput = scene.createProgram("nothing");
    expect(scene, [&] { pass(); scene.draw(noInput, {}).layout = nullptr; }, "begin color2; draw 3; end", "", "no layout, but nobody needs it");
    const auto broken = scene.createProgram("broken");
    scene.run();
    CHECK_EQUAL(scene.errors(), std::string("a program is broken"), "a broken program");
    expect(scene, [&] { pass(); scene.draw(broken, {}); }, "", "", "a draw with a broken program");
}

TEST(WrongTexturesAreBlack)
{
    Scene<> scene;
    const auto two = scene.createProgram("2d 2d vertices"), cube = scene.createProgram("2d cube vertices"), array = scene.createProgram("2d:2 vertices");
    const auto side = scene.filledTexture(TextureType::TEXTURE_CUBE), other = scene.filledTexture(), empty = scene.defineTexture(4, 4);
    const auto missing = scene.handle<TextureHandle>();
    scene.run();
    const auto check = [&](ProgramHandle program, const std::vector<TextureHandle>& textures, const std::string& drawn, const std::string& errors, const char* what) {
        expect(scene, [&] { scene.beginPass(scene.target); scene.draw(program, textures); }, "begin color2; draw 3 " + drawn + "; end", errors, what);
    };
    check(two, {scene.texture, other}, "1@0 5@1", "", "nothing wrong");
    check(two, {scene.texture, missing}, "1@0 black@1", "draw with a destroyed texture", "a destroyed texture");
    check(two, {TextureHandle(), other}, "black@0 5@1", "", "a texture without a format");
    check(two, {scene.texture, empty}, "1@0 black@1", "", "a texture without content");
    check(two, {scene.texture}, "1@0 1@0", "", "a sampler that was not set");
    check(two, {}, "black@0 black@0", "", "no sampler was set");
    check(cube, {scene.texture, side}, "1@0 4@1", "", "a cube");
    check(cube, {scene.texture, other}, "1@0 blackCube@1", "a program expects a cube, but gets a flat texture", "a flat texture for a cube");
    check(cube, {side, side}, "black@0 4@1", "a program expects a flat texture, but gets a cube", "a cube for a flat texture");
    check(cube, {scene.texture}, "1@0 blackCube@1", "", "a cube that was not set gets a unit of its own");

    expect(scene, [&] {
        scene.beginPass(scene.target);
        auto& draw = scene.draw(two, {scene.texture, other});
        scene.bindingOf(draw, 1).slot = 16; }, "begin color2; draw 3 1@0 1@0; end", "texture unit 16 is not supported", "a unit that does not exist");
    expect(scene, [&] {
        scene.beginPass(scene.target);
        auto& draw = scene.draw(two, {scene.texture, other});
        scene.bindingOf(draw, 1).slot = 0; }, "begin color2; draw 3 1@0 5@1; end", "", "two textures for one unit");
    expect(scene, [&] {
        scene.beginPass(scene.target);
        auto& draw = scene.draw(array, {scene.texture, other});
        scene.bindingOf(draw, 1).location = 0;
        scene.bindingOf(draw, 1).element = 1; }, "begin color2; draw 3 1@0 5@1; end", "", "an array of samplers");
    expect(scene, [&] {
        scene.beginPass(scene.target);
        auto& draw = scene.draw(array, {scene.texture, other});
        scene.bindingOf(draw, 1).location = 0;
        scene.bindingOf(draw, 1).element = 2; }, "begin color2; draw 3 1@0 1@0; end", "", "an element that does not exist");

    scene.observed.canPrepare = false;
    check(scene.program, {scene.texture}, "black@0", "", "a texture there is no memory for");
}

TEST(LargeProgramsAreRejected)
{
    Scene<> scene;
    const auto program = scene.createProgram("2d:33 vertices");
    scene.run();
    CHECK_EQUAL(scene.errors(), std::string("a program has 33 textures, more than the supported 32"), "33 textures");
    expect(scene, [&] { scene.beginPass(scene.target); scene.draw(program, {scene.texture}); }, "", "", "a draw with it");
}

TEST(WrongUploadsChangeNothing)
{
    Scene<> scene;
    const auto side = scene.filledTexture(TextureType::TEXTURE_CUBE);
    scene.run();
    const std::string of = " of a texture of 4x4";
    expect(scene, [&] { scene.upload(scene.texture, 2, 2, false).x = 2; }, "upload 2x2", "", "a part");
    expect(scene, [&] { scene.upload(scene.texture, 2, 2, false).x = 3; }, "", "texture update of 2x2 at 3,0 does not fit into level 0" + of, "outside");
    scene.executor.loseDevice();
    CHECK_EQUAL(scene.observed.alive[1].size(), 0u, "a lost device has nothing");

    Scene<> again;
    const auto cube = again.filledTexture(TextureType::TEXTURE_CUBE);
    again.run();
    expect(again, [&] { again.upload(again.texture, 2, 2).level = 1; }, "upload 2x2", "", "a level");
    expect(again, [&] { again.upload(again.texture, 1, 1).level = 3; }, "", "texture update of 1x1 at 0,0 does not fit into level 3" + of, "a level that does not exist");
    expect(again, [&] { again.upload(cube, 4, 4).face = 6; }, "", "texture update of 4x4 at 0,0 does not fit into level 0 of side 6" + of, "a side that does not exist");
    Scene<> flat;
    expect(flat, [&] { flat.upload(flat.texture, 4, 4).face = 1; }, "", "texture update of 4x4 at 0,0 does not fit into level 0 of side 1" + of, "a side of a flat texture");
    expect(flat, [&] { flat.upload(flat.texture, 4, 4).size = 63; }, "", "texture update of 4x4 has 63 bytes, but needs 64", "too little data");
    expect(flat, [&] {
        auto& zeros = flat.upload(flat.texture, 4, 4);
        zeros.data = nullptr;
        zeros.size = 0; }, "upload 4x4", "", "content that follows later");
    expect(flat, [&] { flat.upload(flat.texture, 0, 4); }, "", "", "nothing");
    const auto missing = flat.handle<TextureHandle>();
    expect(flat, [&] { flat.upload(missing, 4, 4); }, "", "upload to a destroyed texture", "a destroyed texture");
    expect(flat, [&] {
        flat.upload(flat.texture, 8, 2);
        flat.upload(flat.texture, 8, 2, false); }, "define 8x2; upload 8x2; upload 8x2", "", "another size defines the texture again");
    const auto other = flat.filledTexture();
    flat.run();
    expect(flat, [&] { flat.upload(other, 8, 8).size = 4; }, "", "texture update of 8x8 has 4 bytes, but needs 256", "a wrong update changes nothing");
    flat.push<UpdateSamplerCommand>().texture = missing;
    flat.push<GenerateMipmapsCommand>().texture = missing;
    flat.run();
    CHECK_EQUAL(flat.errors(), std::string(), "the same destroyed texture is reported once");
}

TEST(MipmapsAreGeneratedOnce)
{
    Scene<> scene;
    const auto generate = [&] {
        scene.push<GenerateMipmapsCommand>().texture = scene.texture;
        return scene.run();
    };
    CHECK_EQUAL(generate(), std::string("mipmaps"), "the first time");
    CHECK_EQUAL(generate(), std::string(), "the second time");
    const auto filled = scene.filledTexture();
    scene.upload(filled, 2, 2).level = 1;
    scene.push<GenerateMipmapsCommand>().texture = filled;
    CHECK_EQUAL(scene.run(), std::string("define 4x4; upload 4x4; upload 2x2"), "levels of the game are kept");
    scene.push<GenerateMipmapsCommand>().texture = scene.target;
    CHECK_EQUAL(scene.run(), std::string(), "targets have none");
}

TEST(OddSizesAreOnlyRepeatedWhereTheyCanBe)
{
    const auto define = [](auto& scene, uint32_t width) {
        const auto texture = scene.defineTexture(width, 4);
        const auto command = scene.packet.template push<CreateTextureCommand>();
        command->texture = texture;
        command->format = PixelFormat::RGBA8888;
        command->width = width;
        command->height = 4;
        command->sampler.sAddressMode = SamplerAddressMode::REPEAT;
        const auto calls = scene.run();
        return calls.substr(calls.rfind("; ") + 2);
    };
    Scene<> scene;
    CHECK_EQUAL(define(scene, 4), std::string("define 4x4 repeated"), "a power of two");
    CHECK_EQUAL(define(scene, 5), std::string("define 5x4"), "another size");
    Scene<RecordedLikeMetal> metal;
    CHECK_EQUAL(define(metal, 5), std::string("define 5x4 repeated"), "another size with Metal");
}

// ------------------------------------------------------------------------------------------------- passes

TEST(PassesAreJoined)
{
    Scene<> scene;
    const auto other = scene.defineTexture(8, 8, TextureUsage::RENDER_TARGET);
    scene.run();
    const auto check = [&](const std::function<void()>& record, const std::string& calls, const char* what) { expect(scene, record, calls, "", what); };
    check([&] { scene.beginPass(scene.target); }, "", "nothing is drawn");
    check([&] { scene.beginPass(scene.target); scene.draw(); scene.beginPass(scene.target); scene.draw(); }, "begin color2; draw 3 1@0; draw 3 1@0; end", "the same target");
    check([&] { scene.beginPass(scene.target); scene.draw(); scene.beginPass(other); scene.draw(); }, "begin color2; draw 3 1@0; end; begin color4; draw 3 1@0; end", "another target");
    check([&] { scene.beginPass(other); scene.beginPass(scene.target); scene.draw(); }, "begin color2; draw 3 1@0; end", "a target nobody draws to");
    check([&] { scene.beginPass(scene.target, true); }, "begin color2 clear color0; end", "a clear without draws");
    check([&] {
        scene.beginPass(scene.target, true).colorValue[0] = 1;
        scene.beginPass(scene.target, true).colorValue[0] = 2;
        scene.draw(); }, "begin color2 clear color2; draw 3 1@0; end", "two clears");
    check([&] { scene.beginPass(other, true); scene.beginPass(scene.target); scene.draw(); }, "begin color4 clear color0; end; begin color2; draw 3 1@0; end", "a clear does not go to the next target");
    check([&] { scene.beginPass(scene.target); scene.draw(); scene.beginPass(scene.target, true); scene.draw(); }, "begin color2; draw 3 1@0; inside: clear color0; draw 3 1@0; end", "a clear between draws");
    check([&] { scene.beginPass({}, true); scene.draw(); }, "begin window clear color0; draw 3 1@0; end", "the window");
    check([&] { scene.beginPass({}).useColor = 0; scene.draw(); }, "begin window; draw 3 1@0 noColor; end", "the window without its color");
    check([&] {
        auto& pass = scene.beginPass({}, true);
        pass.useColor = 0;
        pass.clearDepth = 1; }, "begin window clear depth; end", "only what is used is cleared");

    Scene<RecordedLikeMetal> metal;
    expect(metal, [&] { metal.beginPass(metal.target); metal.draw(); metal.beginPass(metal.target, true); metal.draw(); }, "begin color2; draw 3 1@0; end; begin color2 clear color0; draw 3 1@0; end", "", "a clear between draws with Metal");
}

TEST(PassesKeepAttachmentsNobodyUses)
{
    Scene<> scene;
    const auto check = [&](const std::function<void()>& record, const std::string& calls, const char* what) { expect(scene, record, calls, "", what); };
    const auto drawTested = [&] {
        auto& state = scene.stateOf(scene.draw());
        state.depthTestEnabled = state.stencilTestEnabled = 1;
    };
    check([&] { scene.beginPass(scene.target, false, scene.depth); drawTested(); }, "begin color2+depth3; draw 3 1@0 depth stencil; end", "a target with depth");
    check([&] { scene.beginPass(scene.target); drawTested(); }, "begin color2; draw 3 1@0; end", "without depth every test passes");
    check([&] { scene.beginPass(scene.target, false, scene.depth); drawTested(); scene.beginPass(scene.target); drawTested(); }, "begin color2+depth3; draw 3 1@0 depth stencil; draw 3 1@0; end", "the second pass does not have the depth");
    check([&] { scene.beginPass(scene.target); drawTested(); scene.beginPass(scene.target, false, scene.depth); drawTested(); }, "begin color2; draw 3 1@0; end; begin color2+depth3; draw 3 1@0 depth stencil; end", "the second pass needs more");
    check([&] {
        scene.beginPass(scene.target, false, scene.depth).clearDepth = 1;
        scene.beginPass(scene.target, true);
        drawTested(); }, "begin color2+depth3 clear color0 depth; draw 3 1@0; end", "both before anything is drawn");
    check([&] {
        scene.beginPass(scene.target, false, scene.depth);
        drawTested();
        auto& pass = scene.beginPass(scene.target, true);
        pass.clearDepth = pass.clearStencil = 1;
        drawTested(); }, "begin color2+depth3; draw 3 1@0 depth stencil; inside: clear color0; draw 3 1@0; end", "a pass only clears what it has");
    check([&] {
        scene.beginPass(scene.target, false, scene.depth);
        drawTested();
        scene.beginPass(scene.target);
        scene.draw(scene.program, {scene.depth}); }, "begin color2+depth3; draw 3 1@0 depth stencil; end; begin color2; draw 3 3@0; end", "the depth is read afterwards");
    check([&] {
        scene.beginPass(scene.target, false, scene.depth).clearDepth = 1;
        scene.beginPass(scene.target);
        scene.draw(scene.program, {scene.depth}); }, "begin color2+depth3 clear depth; end; begin color2; draw 3 3@0; end", "the cleared depth is read");
}

TEST(DepthAndStencilAreOneTexture)
{
    Scene<> scene;
    const auto stencil = scene.defineTexture(16, 16, TextureUsage::RENDER_TARGET, PixelFormat::D24S8);
    scene.run();
    expect(scene, [&] {
        scene.beginPass(scene.target, false, scene.depth).stencil = stencil;
        scene.draw(); }, "begin color2+depth4; draw 3 1@0; end", "depth and stencil have to be the same texture, the one for stencil is used", "two textures");
}

TEST(TargetsCanChangeWhileTheyAreDrawnTo)
{
    Scene<> scene;
    const auto check = [&](const std::function<void()>& record, const std::string& calls, const std::string& errors, const char* what) { expect(scene, record, calls, errors, what); };
    const auto begin = [&] { scene.beginPass(scene.target, true); scene.draw(); };
    check([&] { begin(); scene.upload(scene.target, 2, 2, false); scene.draw(); }, "begin color2 clear color0; draw 3 1@0; end; upload 2x2; begin color2; draw 3 1@0; end", "", "an upload");
    check([&] { scene.beginPass(scene.target, true); scene.upload(scene.target, 2, 2, false); }, "begin color2 clear color0; end; upload 2x2", "", "an upload after a clear");
    check([&] { begin(); scene.upload(scene.texture, 2, 2, false); scene.draw(); }, "begin color2 clear color0; draw 3 1@0; upload 2x2; draw 3 1@0; end", "", "an upload to another texture");
    check([&] { begin(); scene.defineTexture(16, 16, TextureUsage::RENDER_TARGET, PixelFormat::RGBA8888, TextureType::TEXTURE_2D, scene.target); scene.draw(); }, "begin color2 clear color0; draw 3 1@0; end; define 16x16; begin color2; draw 3 1@0; end", "", "a new definition");
    check([&] {
        begin();
        auto& read = scene.push<ReadTextureCommand>();
        read.texture = scene.target;
        read.width = read.height = 1;
        scene.draw(); }, "begin color2 clear color0; draw 3 1@0; end; read; begin color2; draw 3 1@0; end", "", "a readback");
    check([&] {
        begin();
        scene.push<PresentCommand>();
        scene.draw(); }, "begin color2 clear color0; draw 3 1@0; end frame; present; begin color2; draw 3 1@0; end", "", "the end of a frame");

    const auto destroyed = scene.defineTexture(8, 8, TextureUsage::RENDER_TARGET);
    scene.run();
    scene.beginPass(destroyed, true);
    scene.draw();
    scene.destroy(destroyed);
    scene.draw();
    scene.draw();
    CHECK_EQUAL(scene.run(), std::string("begin color4 clear color0; draw 3 1@0; end"), "a destroyed target");
    CHECK_EQUAL(scene.errors(), std::string("draw to a destroyed texture"), "a destroyed target: errors");
    scene.beginPass(destroyed, true);
    scene.beginPass(scene.target);
    scene.draw();
    CHECK_EQUAL(scene.run(), std::string("begin color2; draw 3 1@0; end"), "its clear does not go to the next target");
    CHECK_EQUAL(scene.observed.invalid, 0, "invalid calls");
}

TEST(NotEverythingIsATarget)
{
    Scene<> scene;
    const auto cube = scene.filledTexture(TextureType::TEXTURE_CUBE), compressed = scene.defineTexture(8, 8, TextureUsage::READ, PixelFormat::ETC2_RGB);
    scene.run();
    const std::string error = "this texture cannot be drawn to";
    expect(scene, [&] { scene.beginPass(cube, true); scene.draw(); }, "", error, "a cube");
    expect(scene, [&] { scene.beginPass(compressed, true); scene.draw(); }, "", error, "a compressed texture");
    expect(scene, [&] { scene.beginPass(scene.depth, true); scene.draw(); }, "", error, "depth as color");
    expect(scene, [&] { scene.beginPass(scene.target, true, scene.texture); scene.draw(scene.program, {}); }, "", error, "color as depth");
    scene.observed.canOpen = false;
    expect(scene, [&] { scene.beginPass(scene.target, true); scene.draw(); }, "", "", "a pass there is no memory for");
    scene.observed.canOpen = scene.observed.showsSameImages = true;
    scene.observed.opensUntilFailure = 0;
    scene.beginPass(scene.target);
    scene.draw();
    scene.draw();
    scene.draw();
    CHECK_EQUAL(scene.run(), std::string("begin color2; draw 3 1@0; draw 3 1@0 same; end"), "the textures of a draw that was lost are not known");
}

TEST(TexturesAreNotReadWhileTheyAreDrawnTo)
{
    const std::string error = "a texture cannot be read while it is drawn to";
    Scene<> scene;
    expect(scene, [&] { scene.beginPass(scene.target); scene.draw(scene.program, {scene.target}); }, "begin color2; draw 3 black@0; end", error, "a target that reads itself");
    Scene<RecordedLikeOpenGL> openGL;
    expect(openGL, [&] {
        openGL.beginPass(openGL.target);
        openGL.draw();
        openGL.draw(openGL.program, {openGL.target}); }, "begin color2; draw 3 1@0; draw 3 2@0; end", error, "a target that reads itself with OpenGL");
}

// ------------------------------------------------------------------------------------------- everything else

TEST(ImagesAreOnlyLookedUpAgainIfTheyChanged)
{
    Scene<> scene;
    scene.observed.showsSameImages = true;
    const auto two = scene.createProgram("2d vertices");
    scene.run();
    const auto twice = [&](const std::function<void()>& between) {
        scene.beginPass(scene.target);
        scene.draw();
        between();
        scene.draw();
        const auto calls = scene.run();
        return calls.find("same") != std::string::npos;
    };
    CHECK(twice([] {}), "the same textures");
    CHECK(!twice([&] { scene.draw(scene.program, {scene.target}); }), "after other textures");
    CHECK(!twice([&] { scene.upload(scene.texture, 2, 2, false); }), "after an upload");
    CHECK(!twice([&] { scene.push<UpdateSamplerCommand>().texture = scene.texture; }), "after a change of the sampler");
    CHECK(!twice([&] { scene.destroy(scene.handle<TextureHandle>()); scene.filledTexture(); }), "after textures were created");
    CHECK(!twice([&] { scene.beginPass(scene.depth); scene.beginPass({}); }), "with another target");
    CHECK(!twice([&] { scene.draw(two, {scene.texture}); }), "after another program");
    CHECK(twice([&] { scene.update(scene.vertices, 0, 8, false); }), "after an update of a buffer");

    // Work was sent to the GPU between them, so the backend has to note again that the textures are in use.
    scene.beginPass(scene.target);
    scene.draw();
    NativeCall call;
    scene.push<NativeCallCommand>().call = &call;
    scene.draw();
    CHECK(scene.run().find("same") == std::string::npos, "after native calls");
}

TEST(SubmissionsMakeImagesLookedUpAgain)
{
    // Work was sent to the GPU between them, so the backend has to note again that the textures are in use.
    Scene<> scene;
    scene.observed.showsSameImages = true;
    const auto draw = [&scene] {
        scene.beginPass(scene.target);
        scene.draw();
        scene.update(scene.vertices, 0, 4, false);
        scene.draw();
        return scene.run().find("same") != std::string::npos;
    };
    CHECK(draw(), "within one submission");
    scene.observed.submitsUpdates = true;
    CHECK(!draw(), "in two submissions");
}

TEST(NothingHappensWithoutADevice)
{
    Scene<> scene;
    scene.observed.isUsable = false;
    auto payload = scene.packet.addPayload({std::shared_ptr<void>(std::malloc(100), std::free), 100});
    scene.update(scene.vertices, 0, 4, true).payload = payload;
    auto& upload = scene.upload(scene.texture, 4, 4);
    upload.payload = scene.packet.addPayload({std::shared_ptr<void>(std::malloc(200), std::free), 200});
    ProgramSource source{"2d vertices", ""};
    ProgramReflection reflection;
    auto& create = scene.push<CreateProgramCommand>();
    create.program = scene.handle<ProgramHandle>();
    create.source = &source;
    create.reflection = &reflection;
    scene.beginPass(scene.target, true);
    scene.draw();
    ReadbackResult result;
    auto& read = scene.push<ReadTextureCommand>();
    read.texture = scene.texture;
    read.width = read.height = 1;
    read.result = &result;
    scene.push<PresentCommand>();
    CHECK_EQUAL(scene.run(), std::string("present"), "only what may bring the device back");
    CHECK(reflection.linked && reflection.vertexUniformBytes == 16, "the main thread learns what a program has");
    CHECK(!result.pixels, "no pixels");
    CHECK_EQUAL(scene.errors(), std::string(), "no errors");
}

TEST(WhatIsCreatedTwiceIsReleasedOnce)
{
    Scene<> scene;
    const auto count = [&scene] { return std::to_string(scene.observed.alive[0].size()) + " " + std::to_string(scene.observed.alive[1].size()) + " " + std::to_string(scene.observed.alive[2].size()); };
    const auto before = count();
    scene.push<CreateBufferCommand>().buffer = scene.vertices;
    scene.createProgram("2d vertices", scene.program);
    scene.defineTexture(4, 4, TextureUsage::READ, PixelFormat::RGBA8888, TextureType::TEXTURE_2D, scene.texture);
    scene.run();
    CHECK_EQUAL(count(), before, "as many as before");
    CHECK_EQUAL(scene.observed.released, 2, "the first ones are gone");
    CHECK_EQUAL(scene.executor.content(scene.vertices), std::string(), "a new buffer is empty");
    scene.push<DestroyBufferCommand>().buffer = scene.vertices;
    scene.push<DestroyBufferCommand>().buffer = scene.vertices;
    scene.push<DestroyBufferCommand>().buffer = scene.indices;
    scene.push<DestroyProgramCommand>().program = scene.program;
    for (const auto texture : {scene.texture, scene.target, scene.depth})
        scene.destroy(texture);
    scene.run();
    CHECK_EQUAL(count(), std::string("0 0 0"), "everything is gone");
    CHECK_EQUAL(scene.observed.invalid, 0, "nothing is released twice");
}

TEST(FailedUpdatesKeepTheOldSize)
{
    Scene<> scene;
    scene.observed.canUpdate = false;
    scene.update(scene.vertices, 0, 800, true);
    scene.beginPass(scene.target);
    scene.draw().count = 100;
    CHECK_EQUAL(scene.run(), std::string("begin color2; draw 3 1@0; end"), "the buffer has the old content");
}

TEST(ReadbacksStayInside)
{
    Scene<> scene;
    const auto read = [&](TextureHandle texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
        auto& command = scene.push<ReadTextureCommand>();
        command.texture = texture;
        command.x = x;
        command.y = y;
        command.width = width;
        command.height = height;
    };
    expect(scene, [&] { read(scene.texture, 0, 0, 4, 4); }, "read", "", "everything");
    expect(scene, [&] { read(scene.texture, 2, 0, 3, 1); }, "", "readback of 3x1 at 2,0 from a texture of 4x4", "outside");
    expect(scene, [&] { read(scene.target, 0, 0, 4, 0); }, "", "readback of 4x0 at 0,0 from a texture of 16x16", "nothing");
    expect(scene, [&] { read(scene.depth, 0, 0, 1, 1); }, "", "a texture of this format cannot be read", "depth");
    expect(scene, [&] { scene.push<CaptureScreenCommand>(); }, "", "", "an empty screenshot");
    expect(scene, [&] {
        auto& capture = scene.push<CaptureScreenCommand>();
        capture.width = capture.height = 4; }, "capture", "", "a screenshot");
}

TEST(NativeCallsOnlyRunWhereTheyCan)
{
    NativeCall call;
    call.textures.resize(2);
    call.buffers.resize(1);
    Scene<> scene;
    expect(scene, [&] { scene.beginPass(scene.target, true); scene.push<NativeCallCommand>().call = &call; }, "begin color2 clear color0; native 2 1; end", "", "a native call");
    Scene<RecordedLikeVulkan> vulkan;
    expect(vulkan, [&] { vulkan.push<NativeCallCommand>().call = &call; }, "", "NativeRenderCommand is not executed: it calls OpenGL, but the engine draws with another graphics API", "a native call with Vulkan");
}

/** Changes commands at random. Whatever they say, the backend only gets what is valid and nothing is lost. */
template <typename Kind>
static void damageCommands(unsigned int seed)
{
    Scene<Kind> scene;
    std::mt19937 random(seed);
    const auto cube = scene.filledTexture(TextureType::TEXTURE_CUBE);
    const auto two = scene.createProgram("2d cube 2d:2 vertices");
    scene.run();
    const auto value = [&random]() -> uint32_t {
        constexpr uint32_t values[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 15, 16, 17, 31, 32, 63, 255, 65535, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF};
        return values[random() % std::size(values)];
    };
    const auto maybe = [&](auto& field) {
        if (random() % 6 == 0)
            field = static_cast<std::remove_reference_t<decltype(field)>>(value());
    };
    const auto someTexture = [&]() -> TextureHandle {
        const TextureHandle all[] = {scene.texture, scene.target, scene.depth, cube, {}, {99, 1}, {scene.texture.index, 2}};
        return all[random() % std::size(all)];
    };
    for (int round = 0; round < 60; ++round)
    {
        for (int i = 0; i < 12; ++i)
        {
            switch (random() % 9)
            {
                case 0:
                {
                    auto& pass = scene.beginPass(someTexture(), random() % 2 != 0, random() % 2 ? someTexture() : TextureHandle());
                    maybe(pass.useColor);
                    maybe(pass.useDepth);
                    maybe(pass.clearDepth);
                    maybe(pass.clearStencil);
                    if (random() % 5 == 0)
                        pass.stencil = someTexture();
                    break;
                }
                case 1:
                {
                    auto& update = scene.update(random() % 5 ? scene.vertices : scene.indices, 0, 4 + random() % 40, random() % 2 != 0);
                    update.offset = random() % 3 ? 0 : value();
                    update.size = std::min(update.size, 4 + static_cast<uint32_t>(random() % 40));
                    break;
                }
                case 2:
                {
                    auto& upload = scene.upload(someTexture(), 4, 4, random() % 2 != 0);
                    maybe(upload.level);
                    maybe(upload.face);
                    maybe(upload.x);
                    maybe(upload.y);
                    maybe(upload.width);
                    maybe(upload.height);
                    upload.payload = scene.packet.addPayload({std::shared_ptr<void>(std::malloc(8), std::free), 8});
                    break;
                }
                case 3:
                {
                    auto& read = scene.template push<ReadTextureCommand>();
                    read.texture = someTexture();
                    read.width = value();
                    read.height = value();
                    maybe(read.x);
                    break;
                }
                case 4:
                    scene.defineTexture(16, 16, TextureUsage::RENDER_TARGET, PixelFormat::RGBA8888, TextureType::TEXTURE_2D, scene.target);
                    break;
                case 5:
                    scene.observed.isUsable = random() % 4 != 0;
                    scene.observed.canPrepare = random() % 5 != 0;
                    scene.observed.canOpen = random() % 5 != 0;
                    scene.observed.opensUntilFailure = random() % 6;
                    ++scene.observed.submission;
                    break;
                default:
                {
                    std::vector<TextureHandle> textures(random() % 5);
                    for (auto& texture : textures)
                        texture = someTexture();
                    auto& draw = scene.draw(random() % 2 ? scene.program : two, textures);
                    for (uint32_t t = 0; t < draw.textureCount; ++t)
                    {
                        maybe(scene.bindingOf(draw, t).slot);
                        maybe(scene.bindingOf(draw, t).location);
                        maybe(scene.bindingOf(draw, t).element);
                    }
                    maybe(draw.count);
                    maybe(draw.start);
                    maybe(draw.vertexUniformBytes);
                    if (random() % 2)
                    {
                        draw.indexed = 1;
                        draw.indexBuffer = scene.indices;
                    }
                    if (random() % 9 == 0)
                        draw.layout = nullptr;
                    else if (random() % 3 == 0)
                        draw.layout = &scene.overlapping;
                    break;
                }
            }
        }
        scene.run();
        scene.errors();
    }
    CHECK_EQUAL(scene.observed.invalid, 0, "invalid calls, seed " << seed);
}

TEST(DamagedCommandsAreHarmless)
{
    for (unsigned int seed = 0; seed < 120; ++seed)
    {
        damageCommands<Recorded>(seed);
        damageCommands<RecordedLikeOpenGL>(seed);
        damageCommands<RecordedLikeMetal>(seed);
    }
}
