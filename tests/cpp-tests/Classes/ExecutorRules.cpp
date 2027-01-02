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

#include "ExecutorRules.h"

#include "cocos2d.h"
#include "renderer/backend/Device.h"
#include "renderer/backend/thread/FrameScheduler.h"

#include <algorithm>
#include <array>
#include <cstring>

USING_NS_CC;
using namespace cocos2d::backend;

namespace {

using Color = std::array<int, 4>;
constexpr Color RED = {255, 0, 0, 255};
constexpr Color GREEN = {0, 255, 0, 255};
constexpr Color BLUE = {0, 0, 255, 255};
constexpr Color WHITE = {255, 255, 255, 255};
constexpr Color BLACK = {0, 0, 0, 255};
constexpr uint32_t SIZE = 16; ///< Of the texture that is drawn to.

std::string describe(const Color& color)
{
    return StringUtils::format("%d,%d,%d,%d", color[0], color[1], color[2], color[3]);
}

/** An executor of its own with the resources most rules need. Everything happens on the thread of the engine's executor. */
class Probe
{
public:
    struct Program
    {
        ProgramHandle handle;
        ProgramSource source;
        ProgramReflection reflection;
        std::vector<std::byte> vertex, fragment;
        std::string problem;

        int location(const char* name) const
        {
            const auto& samplers = reflection.separateStages ? reflection.fragmentUniforms : reflection.vertexUniforms;
            for (const auto& [key, info] : samplers)
                if (key == name)
                    return info.location;
            return -1;
        }

        // Construct the two payloads independently of ProgramState. A shared layout uses only the vertex block.
        void write(const char* name, const void* data, size_t size)
        {
            const auto put = [&](const auto& uniforms, auto& bytes) {
                for (const auto& [key, info] : uniforms)
                {
                    if (key != name)
                        continue;
                    const auto offset = info.bufferOffset;
                    if (offset > bytes.size() || size > bytes.size() - offset || size > info.size)
                    {
                        problem = std::string("uniform exceeds its reflected range: ") + name;
                        return;
                    }
                    std::memcpy(bytes.data() + offset, data, size);
                }
            };
            put(reflection.vertexUniforms, vertex);
            put(reflection.fragmentUniforms, fragment);
        }

        void set(const char* name, const std::array<float, 4>& value)
        {
            write(name, value.data(), sizeof(value));
        }
        void setBooleans(const char* name, const std::vector<int>& values)
        {
            const auto& uniforms = reflection.separateStages ? reflection.fragmentUniforms : reflection.vertexUniforms;
            const auto field = std::find_if(uniforms.begin(), uniforms.end(), [&](const auto& item) { return item.first == name; });
            if (field != uniforms.end() && field->second.componentSize == 1)
            {
                // Metal stores each bool in one byte. Padding in the zero-initialized block stays zero.
                const std::vector<uint8_t> packed(values.begin(), values.end());
                write(name, packed.data(), packed.size());
            }
            else
                write(name, values.data(), values.size() * sizeof(int));
        }
    };

    Probe()
    : _packet(_pool, _uploadBytes)
    , executor(createRenderExecutor(_reports))
    {
        // Raw clip coordinates bypass the engine projection. Put the triangle halfway through the depth range.
        const float z = Renderer::getActiveRenderBackend() == RenderBackend::METAL ? 0.5f : 0.0f;
        const float vertices[] = {-1, -1, z, 1, 0, 0, 3, -1, z, 1, 2, 0, -1, 3, z, 1, 0, 2};
        const uint16_t indices[] = {0, 1, 2, 0};
        layout.id = 1;
        layout.stride = 6 * sizeof(float);
        layout.attributeCount = 2;

        createProgram(plain, "regression_Rule", "regression_Rule");
        createProgram(two, "regression_Rule", "regression_RuleTwo");
        createProgram(cube, "regression_Rule", "regression_RuleCube");
        createProgram(noInput, "regression_RuleNoInput", "regression_RuleNoInput");
        createProgram(booleans, "regression_Rule", "regression_RuleBoolean");
        layout.attributes[0] = {attribute("a_position"), VertexFormat::FLOAT4, 0, 0};
        layout.attributes[1] = {attribute("a_texCoord"), VertexFormat::FLOAT2, 4 * sizeof(float), 0};
        noInput.set("u_position", {0, 0, 0, 1});

        vertexBuffer = createBuffer(BufferType::VERTEX, vertices, sizeof(vertices));
        indexBuffer = createBuffer(BufferType::INDEX, indices, sizeof(indices));
        red = createTexture(RED);
        green = createTexture(GREEN);
        white = createTexture(WHITE);
        greenCube = createTexture(GREEN, TextureType::TEXTURE_CUBE);
        target = defineTexture(SIZE, SIZE, PixelFormat::RGBA8888, TextureUsage::RENDER_TARGET);
        run();
        _errors.clear();
    }

    template <typename T>
    T& push() { return *_packet.push<T>(); }

    // ---- resources

    BufferHandle nextBuffer() { return handle<BufferHandle>(); }
    BufferHandle createBuffer(BufferType type, const void* data, uint32_t size)
    {
        auto& create = push<CreateBufferCommand>();
        create.buffer = nextBuffer();
        create.capacity = size;
        create.type = type;
        create.usage = BufferUsage::DYNAMIC;
        const auto buffer = create.buffer;
        if (data)
            updateBuffer(buffer, data, 0, size, true);
        return buffer;
    }
    void updateBuffer(BufferHandle buffer, const void* data, uint32_t offset, uint32_t size, bool replaceAll)
    {
        auto& update = push<UpdateBufferCommand>();
        update.buffer = buffer;
        update.data = _packet.copyData(data, size);
        update.offset = offset;
        update.size = size;
        update.payload = -1;
        update.replaceAll = replaceAll;
    }
    /** A buffer whose content is only for one frame. */
    BufferHandle createStream(BufferType type)
    {
        auto& create = push<CreateBufferCommand>();
        create.buffer = nextBuffer();
        create.type = type;
        create.usage = BufferUsage::STREAM;
        return create.buffer;
    }
    void updateStream(BufferHandle buffer, BufferType type, const void* data, std::size_t size, std::size_t alignment = 16)
    {
        auto& update = push<UpdateBufferCommand>();
        update.buffer = buffer;
        update.data = std::memcpy(_packet.allocateStream(type, size, alignment), data, size);
        update.size = static_cast<uint32_t>(size);
        update.payload = -1;
        update.replaceAll = 1;
        update.streamChunk = static_cast<uint32_t>(_packet.streamChunks(type).size() - 1);
    }
    void endFrame() { push<PresentCommand>(); }

    TextureHandle defineTexture(uint32_t width, uint32_t height, PixelFormat format = PixelFormat::RGBA8888, TextureUsage usage = TextureUsage::READ, TextureType type = TextureType::TEXTURE_2D, TextureHandle existing = {})
    {
        auto& create = push<CreateTextureCommand>();
        create.texture = existing.isValid() ? existing : handle<TextureHandle>();
        create.type = type;
        create.format = format;
        create.usage = usage;
        create.width = width;
        create.height = height;
        create.bitsPerElement = 32;
        create.sampler = SamplerDescriptor(SamplerFilter::NEAREST, SamplerFilter::NEAREST, SamplerAddressMode::CLAMP_TO_EDGE, SamplerAddressMode::CLAMP_TO_EDGE);
        const auto texture = create.texture;
        if (usage == TextureUsage::RENDER_TARGET)
        {
            // Like the engine, which wants zeros in what is drawn to.
            auto& zeros = upload(texture, nullptr, width * height * 4, width, height);
            zeros.wholeLevel = 1;
        }
        return texture;
    }
    UploadTextureCommand& upload(TextureHandle texture, const void* data, uint32_t size, uint32_t width, uint32_t height)
    {
        const void* copy = data ? _packet.copyData(data, size) : nullptr;
        auto& update = push<UploadTextureCommand>();
        update.texture = texture;
        update.data = copy;
        update.size = size;
        update.payload = -1;
        update.width = width;
        update.height = height;
        return update;
    }
    /** Fills a level of a texture with one color. */
    UploadTextureCommand& fill(TextureHandle texture, const Color& color, uint32_t width = 4, uint32_t height = 4)
    {
        std::vector<uint8_t> pixels;
        for (uint32_t i = 0; i < width * height; ++i)
            for (const int channel : color)
                pixels.push_back(static_cast<uint8_t>(channel));
        auto& update = upload(texture, pixels.data(), static_cast<uint32_t>(pixels.size()), width, height);
        update.wholeLevel = 1;
        return update;
    }
    TextureHandle createTexture(const Color& color, TextureType type = TextureType::TEXTURE_2D)
    {
        const auto texture = defineTexture(4, 4, PixelFormat::RGBA8888, TextureUsage::READ, type);
        for (uint32_t face = 0; face < (type == TextureType::TEXTURE_CUBE ? 6u : 1u); ++face)
            fill(texture, color).face = face;
        return texture;
    }
    void destroyTexture(TextureHandle texture) { push<DestroyTextureCommand>().texture = texture; }

    void createProgram(Program& program, const std::string& vertex, const std::string& fragment)
    {
        const auto read = [](const std::string& file) { return FileUtils::getInstance()->getStringFromFile("Shaders/" + file); };
        program.handle = handle<ProgramHandle>();
        program.source = {read(vertex + ".vert"), read(fragment + ".frag")};
        auto& create = push<CreateProgramCommand>();
        create.program = program.handle;
        create.source = &program.source;
        create.reflection = &program.reflection;
        run();
        if (!program.reflection.linked)
            _broken = fragment + " was not created";
        program.vertex.resize(program.reflection.vertexUniformBytes);
        program.fragment.resize(program.reflection.fragmentUniformBytes);
        program.set("u_color", {1, 1, 1, 1});
    }

    // ---- drawing

    BeginPassCommand& beginPass(TextureHandle color, const Color* clear = nullptr)
    {
        auto& pass = push<BeginPassCommand>();
        pass.color = color;
        pass.useColor = 1;
        pass.depthValue = 1;
        pass.clearColor = clear != nullptr;
        if (clear)
            for (int i = 0; i < 4; ++i)
                pass.colorValue[i] = static_cast<float>((*clear)[i]) / 255;
        return pass;
    }
    backend::DrawState& newState()
    {
        auto state = new (_packet.allocateData(sizeof(backend::DrawState))) backend::DrawState{};
        state->viewportWidth = state->viewportHeight = SIZE;
        state->writeMask = ColorWriteMask::ALL;
        state->depthCompare = CompareFunction::LESS_EQUAL;
        state->stencilFront.compare = state->stencilBack.compare = CompareFunction::ALWAYS;
        state->lineWidth = 1;
        return *state;
    }
    /** Draws a triangle over everything. The textures belong to the samplers with these names. */
    DrawCommand& draw(const Program& program, const std::vector<std::pair<const char*, TextureHandle>>& textures)
    {
        auto bindings = reinterpret_cast<TextureBinding*>(_packet.allocateData(sizeof(TextureBinding) * (textures.size() + 1)));
        uint32_t count = 0;
        for (const auto& [name, texture] : textures)
        {
            bindings[count] = {texture, program.location(name), count, 0, 1, ShaderStage::FRAGMENT};
            ++count;
        }
        const auto& state = newState();
        const auto vertex = _packet.copyData(program.vertex.data(), program.vertex.size());
        const auto fragment = _packet.copyData(program.fragment.data(), program.fragment.size());
        auto& command = push<DrawCommand>();
        command.program = program.handle;
        command.vertexBuffer = vertexBuffer;
        command.layout = &layout;
        command.state = &state;
        command.vertexUniforms = vertex;
        command.fragmentUniforms = fragment;
        command.vertexUniformBytes = program.reflection.vertexUniformBytes;
        command.fragmentUniformBytes = program.reflection.fragmentUniformBytes;
        command.textures = bindings;
        command.textureCount = count;
        command.primitive = PrimitiveType::TRIANGLE;
        command.count = 3;
        return command;
    }
    DrawCommand& drawRed() { return draw(plain, {{"u_texture", red}}); }
    static backend::DrawState& stateOf(DrawCommand& command) { return const_cast<backend::DrawState&>(*command.state); }
    static TextureBinding& bindingOf(DrawCommand& command, int index = 0) { return const_cast<TextureBinding&>(command.textures[index]); }

    // ---- results

    /** Executes what was recorded. */
    void run()
    {
        _packet.serial = ++_serial;
        executor->execute(_packet);
        std::vector<std::shared_ptr<ReadbackResult>> finished;
        _packet.recycle(finished);
        bool isLost = false;
        std::vector<std::string> errors;
        _reports.take(errors, isLost);
        _errors.insert(_errors.end(), errors.begin(), errors.end());
    }
    std::shared_ptr<ReadbackResult> read(TextureHandle texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height, bool isFlipped = false)
    {
        auto result = std::make_shared<ReadbackResult>();
        auto& command = push<ReadTextureCommand>();
        command.texture = texture;
        command.x = x;
        command.y = y;
        command.width = width;
        command.height = height;
        command.flip = isFlipped;
        command.result = result.get();
        _packet.addReadback(result);
        return result;
    }
    /** The color in the middle of what was drawn to. */
    std::string pixel(TextureHandle texture = {}, uint32_t x = SIZE / 2, uint32_t y = SIZE / 2)
    {
        const auto result = read(texture.isValid() ? texture : target, x, y, 1, 1);
        run();
        const auto bytes = static_cast<const uint8_t*>(result->pixels.get());
        return bytes ? describe({bytes[0], bytes[1], bytes[2], bytes[3]}) : "nothing";
    }
    std::vector<std::string> takeErrors()
    {
        for (const auto program : {&plain, &two, &cube, &noInput, &booleans})
            if (!program->problem.empty())
                _errors.push_back(program->problem);
        if (!_broken.empty())
            _errors.push_back(_broken);
        return std::exchange(_errors, {});
    }

private:
    template <typename Handle>
    Handle handle()
    {
        Handle result;
        result.index = ++_lastHandle;
        result.generation = 1;
        return result;
    }
    uint32_t attribute(const char* name) const
    {
        for (const auto& item : plain.reflection.attributes)
            if (item.attributeName == name)
                return static_cast<uint32_t>(item.location);
        return 0;
    }

    ChunkPool _pool;
    std::atomic<std::size_t> _uploadBytes{0};
    ExecutorReports _reports;
    FramePacket _packet;
    std::vector<std::string> _errors;
    std::string _broken; ///< Why no result can be trusted.
    uint64_t _serial = 0;
    uint32_t _lastHandle = 0;

public:
    std::unique_ptr<RenderExecutor> executor;
    VertexLayoutData layout;
    Program plain, two, cube, noInput, booleans;
    BufferHandle vertexBuffer, indexBuffer;
    TextureHandle red, green, white, greenCube, target;
};

struct Rule
{
    const char* name;
    /** The colors, then what is reported. */
    const char* expected;
    /** Records commands and returns what to compare. It is called three times, to see whether errors are repeated. */
    std::function<std::string(Probe&)> run;
};

std::string drawInto(Probe& probe, const std::function<void()>& draw)
{
    probe.beginPass(probe.target, &BLUE);
    draw();
    return probe.pixel();
}

const uint16_t WHOLE_TRIANGLE[] = {0, 1, 2, 0}, NO_TRIANGLE[] = {0, 0, 0, 0};
/** The vertices of drawRed(), and as many bytes that draw nothing. */
const float WHOLE_VERTICES[] = {-1, -1, 0, 1, 0, 0, 3, -1, 0, 1, 2, 0, -1, 3, 0, 1, 0, 2}, NO_VERTICES[18] = {};

void drawIndexed(Probe& probe, TextureHandle texture, BufferHandle indices)
{
    auto& draw = probe.draw(probe.plain, {{"u_texture", texture}});
    draw.indexed = 1;
    draw.indexBuffer = indices;
}

/** Vertices that draw nothing. */
BufferHandle createEmptyTriangle(Probe& probe)
{
    const float zeros[18] = {};
    return probe.createBuffer(BufferType::VERTEX, zeros, sizeof(zeros));
}

const std::vector<Rule>& rules()
{
    static const std::vector<Rule> list = {
        {"NothingWrong", "255,0,0,255", [](Probe& p) { return drawInto(p, [&] { p.drawRed(); }); }},
        {"BooleanUniforms", "255,0,255,255", [](Probe& p) { return drawInto(p, [&] {
            p.booleans.setBooleans("u_first", {1});
            p.booleans.setBooleans("u_rest", {0, 1, 1});
            p.draw(p.booleans, {});
        }); }},

        // ---- buffers
        {"DestroyedVertexBuffer", "0,0,255,255 | draw with a destroyed buffer", [](Probe& p) { return drawInto(p, [&] { p.drawRed().vertexBuffer = p.nextBuffer(); }); }},
        {"DestroyedIndexBuffer", "0,0,255,255 | draw with a destroyed buffer", [](Probe& p) { return drawInto(p, [&] {
             auto& draw = p.drawRed();
             draw.indexed = 1;
             draw.indexBuffer = p.nextBuffer(); }); }},
        {"EmptyVertexBuffer", "0,0,255,255 | draw with a buffer that has no content", [](Probe& p) { return drawInto(p, [&] {
             const auto empty = p.createBuffer(BufferType::VERTEX, nullptr, 64);
             p.drawRed().vertexBuffer = empty; }); }},
        {"EmptyIndexBuffer", "0,0,255,255 | draw with a buffer that has no content", [](Probe& p) { return drawInto(p, [&] {
             const auto empty = p.createBuffer(BufferType::INDEX, nullptr, 64);
             auto& draw = p.drawRed();
             draw.indexed = 1;
             draw.indexBuffer = empty; }); }},
        {"BufferUpdateBehindTheEnd", "255,0,0,255 | buffer update of 256 bytes at 16 exceeds its 72 bytes", [](Probe& p) { return drawInto(p, [&] {
             const float garbage[64] = {};
             p.updateBuffer(p.vertexBuffer, garbage, 16, sizeof(garbage), false);
             p.drawRed(); }); }},
        {"IndicesBehindTheEnd", "0,0,255,255 | draw reads past the end of its index buffer", [](Probe& p) { return drawInto(p, [&] {
             auto& draw = p.drawRed();
             draw.indexed = 1;
             draw.indexBuffer = p.indexBuffer;
             draw.count = 6; }); }},
        {"IndicesStartInsideAnIndex", "0,0,255,255 | draw starts at byte 1 of its index buffer, which is inside an index", [](Probe& p) { return drawInto(p, [&] {
             auto& draw = p.drawRed();
             draw.indexed = 1;
             draw.indexBuffer = p.indexBuffer;
             draw.start = 1; }); }},
        {"VerticesBehindTheEnd", "255,0,0,255 | draw of vertices 0 to 3000, but its buffer has 3", [](Probe& p) { return drawInto(p, [&] { p.drawRed().count = 3000; }); }},
        {"FirstVertexBehindTheEnd", "0,0,255,255 | draw of vertices 3000 to 3003, but its buffer has 3", [](Probe& p) { return drawInto(p, [&] { p.drawRed().start = 3000; }); }},
        {"BufferCreatedTwice", "255,0,0,255", [](Probe& p) { return drawInto(p, [&] {
             auto& again = p.push<CreateBufferCommand>();
             again.buffer = p.vertexBuffer;
             const float vertices[] = {-1, -1, 0, 1, 0, 0, 3, -1, 0, 1, 2, 0, -1, 3, 0, 1, 0, 2};
             p.updateBuffer(p.vertexBuffer, vertices, 0, sizeof(vertices), true);
             p.drawRed(); }); }},
        {"IndexBuffersTakeTurns", "255,0,0,255 0,255,0,255 255,0,0,255", [](Probe& p) {
             // Only the third one draws something. Other vertices are used in between, or nothing would have to be bound again.
             const auto other = createEmptyTriangle(p);
             std::vector<BufferHandle> buffers;
             for (int i = 0; i < 6; ++i)
                 buffers.push_back(p.createBuffer(BufferType::INDEX, i == 2 ? WHOLE_TRIANGLE : NO_TRIANGLE, sizeof(WHOLE_TRIANGLE)));
             std::string result;
             for (const auto texture : {p.red, p.green, p.red})
             {
                 result += (result.empty() ? "" : " ") + drawInto(p, [&] {
                     for (std::size_t i = 0; i < buffers.size(); ++i)
                     {
                         p.drawRed().vertexBuffer = other;
                         drawIndexed(p, i == 2 ? texture : p.white, buffers[i]);
                     } });
             }
             for (const auto buffer : buffers)
                 p.push<DestroyBufferCommand>().buffer = buffer;
             return result; }},
        {"IndexBufferCreatedTwice", "255,0,0,255 255,0,0,255 255,0,0,255 0,0,255,255", [](Probe& p) {
             const auto other = createEmptyTriangle(p);
             const auto buffer = p.createBuffer(BufferType::INDEX, WHOLE_TRIANGLE, sizeof(WHOLE_TRIANGLE));
             std::string result;
             for (int i = 0; i < 4; ++i)
             {
                 if (i == 3)
                 {
                     auto& again = p.push<CreateBufferCommand>();
                     again.buffer = buffer;
                     again.type = BufferType::INDEX;
                     p.updateBuffer(buffer, NO_TRIANGLE, 0, sizeof(NO_TRIANGLE), true);
                 }
                 result += (i ? " " : "") + drawInto(p, [&] {
                     p.drawRed().vertexBuffer = other;
                     drawIndexed(p, p.red, buffer); });
             }
             return result; }},
        {"LayoutsTakeTurns", "255,0,0,255 0,255,0,255 255,0,0,255", [](Probe& p) {
             // The second layout only finds zeros.
             const float vertices[] = {-1, -1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 3, -1, 0, 1, 2, 0, 0, 0, 0, 0, 0, 0, -1, 3, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0};
             const auto buffer = p.createBuffer(BufferType::VERTEX, vertices, sizeof(vertices));
             auto first = p.layout, second = p.layout;
             first.stride = second.stride = 12 * sizeof(float);
             first.id = 2;
             second.id = 3;
             for (uint32_t i = 0; i < second.attributeCount; ++i)
                 second.attributes[i].offset += 6 * sizeof(float);
             std::string result;
             for (const auto texture : {p.red, p.green, p.red})
             {
                 result += (result.empty() ? "" : " ") + drawInto(p, [&] {
                     p.drawRed().vertexBuffer = createEmptyTriangle(p);
                     for (const auto layout : {&first, &second})
                     {
                         auto& draw = p.draw(p.plain, {{"u_texture", layout == &first ? texture : p.white}});
                         draw.vertexBuffer = buffer;
                         draw.layout = layout;
                     } });
             }
             return result; }},

        // ---- streams
        {"StreamsAreUploadedTogether", "255,0,0,255 0,255,0,255 255,0,0,255", [](Probe& p) {
             // They begin at a whole number of vertices, and then behind a part of one.
             std::string result;
             const auto stream = p.createStream(BufferType::VERTEX), other = p.createStream(BufferType::VERTEX);
             for (const auto& [texture, alignment] : {std::pair(p.red, p.layout.stride), std::pair(p.green, 16u), std::pair(p.red, p.layout.stride)})
             {
                 result += (result.empty() ? "" : " ") + drawInto(p, [&] {
                     p.updateStream(other, BufferType::VERTEX, NO_VERTICES, 56);
                     p.updateStream(stream, BufferType::VERTEX, WHOLE_VERTICES, sizeof(WHOLE_VERTICES), alignment);
                     p.draw(p.plain, {{"u_texture", texture}}).vertexBuffer = stream;
                     p.updateStream(other, BufferType::VERTEX, NO_VERTICES, sizeof(NO_VERTICES), p.layout.stride);
                     p.draw(p.plain, {{"u_texture", p.white}}).vertexBuffer = other; });
             }
             return result; }},
        {"StreamHasTwoContentsInAFrame", "255,0,0,255 0,255,0,255", [](Probe& p) {
             // Every draw sees what was set last before it.
             std::string result;
             const auto stream = p.createStream(BufferType::VERTEX);
             for (const bool isFirst : {true, false})
             {
                 result += (result.empty() ? "" : " ") + drawInto(p, [&] {
                     p.updateStream(stream, BufferType::VERTEX, isFirst ? WHOLE_VERTICES : NO_VERTICES, sizeof(WHOLE_VERTICES));
                     p.drawRed().vertexBuffer = stream;
                     p.updateStream(stream, BufferType::VERTEX, isFirst ? NO_VERTICES : WHOLE_VERTICES, sizeof(WHOLE_VERTICES));
                     p.draw(p.plain, {{"u_texture", p.green}}).vertexBuffer = stream; });
             }
             return result; }},
        {"StreamsWithIndices", "255,0,0,255 0,255,0,255", [](Probe& p) {
             std::string result;
             const auto vertices = p.createStream(BufferType::VERTEX), indices = p.createStream(BufferType::INDEX), others = p.createStream(BufferType::INDEX);
             for (const auto texture : {p.red, p.green})
             {
                 result += (result.empty() ? "" : " ") + drawInto(p, [&] {
                     // Indices in a stream for vertices that are not in one, and both in streams.
                     p.updateStream(others, BufferType::INDEX, NO_TRIANGLE, sizeof(NO_TRIANGLE));
                     p.updateStream(indices, BufferType::INDEX, WHOLE_TRIANGLE, sizeof(WHOLE_TRIANGLE));
                     drawIndexed(p, texture == p.red ? texture : p.white, texture == p.red ? indices : others);
                     p.updateStream(vertices, BufferType::VERTEX, NO_VERTICES, 40);
                     p.updateStream(vertices, BufferType::VERTEX, WHOLE_VERTICES, sizeof(WHOLE_VERTICES));
                     auto& draw = p.draw(p.plain, {{"u_texture", texture == p.red ? p.white : texture}});
                     draw.vertexBuffer = vertices;
                     draw.indexed = 1;
                     draw.indexBuffer = texture == p.red ? others : indices; });
             }
             return result; }},
        {"StreamIsLargerThanAChunk", "255,0,0,255", [](Probe& p) { return drawInto(p, [&] {
             const auto stream = p.createStream(BufferType::VERTEX), other = p.createStream(BufferType::VERTEX);
             std::vector<float> vertices(ChunkPool::CHUNK_SIZE / sizeof(float) / 6 * 6 + 6 * 100);
             std::copy(std::begin(WHOLE_VERTICES), std::end(WHOLE_VERTICES), vertices.end() - 18);
             p.updateStream(other, BufferType::VERTEX, NO_VERTICES, sizeof(NO_VERTICES), p.layout.stride);
             p.updateStream(stream, BufferType::VERTEX, vertices.data(), vertices.size() * sizeof(float), p.layout.stride);
             auto& draw = p.drawRed();
             draw.vertexBuffer = stream;
             draw.start = static_cast<uint32_t>(vertices.size() / 6 - 3); }); }},
        {"StreamStaysInOtherPacketsOfTheFrame", "255,0,0,255 255,0,0,255", [](Probe& p) {
             // The second time, the packet with the content also has the end of the frame before.
             std::string result;
             const auto stream = p.createStream(BufferType::VERTEX), other = p.createStream(BufferType::VERTEX);
             for (int i = 0; i < 2; ++i)
             {
                 p.updateStream(stream, BufferType::VERTEX, WHOLE_VERTICES, sizeof(WHOLE_VERTICES));
                 p.run();
                 p.updateStream(other, BufferType::VERTEX, NO_VERTICES, sizeof(NO_VERTICES));
                 p.run();
                 result += (i ? " " : "") + drawInto(p, [&] {
                     p.updateStream(other, BufferType::VERTEX, NO_VERTICES, sizeof(NO_VERTICES));
                     p.drawRed().vertexBuffer = stream; });
                 p.endFrame();
             }
             return result; }},
        {"StreamOfAnEarlierFrame", "255,0,0,255 0,0,255,255 0,255,0,255 | draw with a BufferUsage::STREAM buffer that got no content in this frame", [](Probe& p) {
             std::string result;
             const auto stream = p.createStream(BufferType::VERTEX);
             for (int frame = 0; frame < 3; ++frame)
             {
                 result += (frame ? " " : "") + drawInto(p, [&] {
                     if (frame != 1)
                         p.updateStream(stream, BufferType::VERTEX, WHOLE_VERTICES, sizeof(WHOLE_VERTICES));
                     p.draw(p.plain, {{"u_texture", frame ? p.green : p.red}}).vertexBuffer = stream; });
                 p.endFrame();
             }
             return result; }},
        {"StreamIndicesOfAnEarlierFrame", "255,0,0,255 0,0,255,255 | draw with a BufferUsage::STREAM buffer that got no content in this frame", [](Probe& p) {
             std::string result;
             const auto indices = p.createStream(BufferType::INDEX);
             p.updateStream(indices, BufferType::INDEX, WHOLE_TRIANGLE, sizeof(WHOLE_TRIANGLE));
             for (int frame = 0; frame < 2; ++frame)
             {
                 result += (frame ? " " : "") + drawInto(p, [&] { drawIndexed(p, p.red, indices); });
                 p.endFrame();
             }
             return result; }},

        // ---- draws
        {"NoVertices", "0,0,255,255", [](Probe& p) { return drawInto(p, [&] { p.drawRed().count = 0; }); }},
        {"NoViewport", "0,0,255,255", [](Probe& p) { return drawInto(p, [&] {
             auto& state = Probe::stateOf(p.drawRed());
             state.viewportWidth = 0; }); }},
        {"WrongUniformSize", "0,0,255,255 | uniform data does not match the program", [](Probe& p) { return drawInto(p, [&] {
             auto& draw = p.drawRed();
             auto& size = draw.fragmentUniformBytes ? draw.fragmentUniformBytes : draw.vertexUniformBytes;
             size -= 4; }); }},
        {"NoLayoutButAttributes", "0,0,255,255 | draw without a vertex layout, but its program needs vertices", [](Probe& p) { return drawInto(p, [&] { p.drawRed().layout = nullptr; }); }},
        {"NoLayoutNoAttributes", "255,0,0,255", [](Probe& p) { return drawInto(p, [&] {
             p.noInput.set("u_color", {1, 0, 0, 1});
             auto& draw = p.draw(p.noInput, {});
             draw.layout = nullptr;
             draw.primitive = PrimitiveType::POINT;
             draw.count = 1; }); }},
        {"ScissorOutside", "0,0,255,255", [](Probe& p) { return drawInto(p, [&] {
             auto& state = Probe::stateOf(p.drawRed());
             state.scissorEnabled = 1;
             state.scissorX = 100;
             state.scissorWidth = state.scissorHeight = 10; }); }},
        {"ScissorNegative", "255,0,0,255", [](Probe& p) { return drawInto(p, [&] {
             auto& state = Probe::stateOf(p.drawRed());
             state.scissorEnabled = 1;
             state.scissorX = state.scissorY = -5;
             state.scissorWidth = state.scissorHeight = 100; }); }},

        // ---- textures of draws
        {"DestroyedTexture", "0,0,0,255 | draw with a destroyed texture", [](Probe& p) { return drawInto(p, [&] {
             p.draw(p.plain, {{"u_texture", p.white}});
             const auto texture = p.createTexture(RED);
             p.destroyTexture(texture);
             p.draw(p.plain, {{"u_texture", texture}}); }); }},
        {"TextureWithoutFormat", "0,0,0,255", [](Probe& p) { return drawInto(p, [&] { p.draw(p.plain, {{"u_texture", TextureHandle()}}); }); }},
        {"TextureWithoutContent", "0,0,0,255", [](Probe& p) { return drawInto(p, [&] {
             const auto texture = p.defineTexture(4, 4);
             p.draw(p.plain, {{"u_texture", texture}}); }); }},
        {"SamplerNotSet", "255,255,0,255", [](Probe& p) { return drawInto(p, [&] { p.draw(p.two, {{"u_texture", p.white}}); }); }},
        {"NoSamplerSet", "0,0,0,255", [](Probe& p) { return drawInto(p, [&] {
             p.draw(p.plain, {{"u_texture", p.white}});
             p.draw(p.plain, {}); }); }},
        {"CubeSamplerNotSet", "255,0,0,255", [](Probe& p) { return drawInto(p, [&] { p.draw(p.cube, {{"u_texture", p.white}}); }); }},
        {"CubeForFlatSampler", "0,0,0,255 | a program expects a flat texture, but gets a cube", [](Probe& p) { return drawInto(p, [&] {
             p.draw(p.plain, {{"u_texture", p.white}});
             p.draw(p.plain, {{"u_texture", p.greenCube}}); }); }},
        {"FlatForCubeSampler", "255,0,0,255 | a program expects a cube, but gets a flat texture", [](Probe& p) { return drawInto(p, [&] { p.draw(p.cube, {{"u_texture", p.white}, {"u_cube", p.green}}); }); }},
        {"CubeForCubeSampler", "255,255,0,255", [](Probe& p) { return drawInto(p, [&] { p.draw(p.cube, {{"u_texture", p.white}, {"u_cube", p.greenCube}}); }); }},
        {"TooHighUnit", "255,255,0,255 | texture unit 40 is not supported", [](Probe& p) { return drawInto(p, [&] {
             auto& draw = p.draw(p.two, {{"u_texture", p.white}, {"u_second", p.green}});
             Probe::bindingOf(draw, 1).slot = 40; }); }},
        {"UnknownLocation", "255,0,0,255", [](Probe& p) { return drawInto(p, [&] {
             auto& draw = p.draw(p.two, {{"u_texture", p.red}, {"u_second", p.green}});
             Probe::bindingOf(draw, 1).location = 4000; }); }},
        {"RepeatedOddSize", "0,255,0,255", [](Probe& p) { return drawInto(p, [&] {
             // 3 pixels wide: red, red, green. The middle of the target reads at 1.5.
             const auto texture = p.defineTexture(3, 1);
             const uint8_t pixels[] = {255, 0, 0, 255, 255, 0, 0, 255, 0, 255, 0, 255};
             p.upload(texture, pixels, sizeof(pixels), 3, 1).wholeLevel = 1;
             auto& sampler = p.push<UpdateSamplerCommand>();
             sampler.texture = texture;
             sampler.sampler = SamplerDescriptor(SamplerFilter::NEAREST, SamplerFilter::NEAREST, SamplerAddressMode::REPEAT, SamplerAddressMode::REPEAT);
             const float vertices[] = {-1, -1, 0, 1, 1, 0, 3, -1, 0, 1, 3, 0, -1, 3, 0, 1, 1, 2};
             const auto buffer = p.createBuffer(BufferType::VERTEX, vertices, sizeof(vertices));
             p.draw(p.plain, {{"u_texture", texture}}).vertexBuffer = buffer; }); }},

        // ---- changes of textures
        {"PreservePartialUploads", "0,255,0,255 0,255,0,255 0,0,255,255 255,0,0,255", [](Probe& p) {
             // Write while the draw still needs the old content, then again after a synchronous read.
             const auto texture = p.createTexture(RED);
             p.beginPass(p.target);
             p.draw(p.plain, {{"u_texture", texture}});
             p.fill(texture, GREEN, 1, 1).wholeLevel = 0;
             const auto first = p.pixel(texture, 0, 0);
             auto& update = p.fill(texture, BLUE, 1, 1);
             update.wholeLevel = 0;
             update.x = 1;
             const auto kept = p.pixel(texture, 0, 0);
             const auto added = p.pixel(texture, 1, 0);
             return first + " " + kept + " " + added + " " + p.pixel(texture, 2, 0); }},
        {"UploadOutside", "255,0,0,255 | texture update of 4x4 at 2,0 does not fit into level 0 of a texture of 4x4", [](Probe& p) { return drawInto(p, [&] {
             auto& update = p.fill(p.red, GREEN);
             update.x = 2;
             update.wholeLevel = 0;
             p.drawRed(); }); }},
        {"UploadLargerThanTheTexture", "0,255,0,255", [](Probe& p) { return drawInto(p, [&] {
             const auto texture = p.createTexture(RED);
             p.fill(texture, GREEN, 8, 8);
             p.draw(p.plain, {{"u_texture", texture}}); }); }},
        {"UploadTooShort", "255,0,0,255 | texture update of 4x4 has 8 bytes, but needs 64", [](Probe& p) { return drawInto(p, [&] {
             auto& update = p.fill(p.red, GREEN);
             update.size = 8; // The data is long enough, so that nothing bad happens if this is ignored.
             update.wholeLevel = 0;
             p.drawRed(); }); }},
        {"UploadToMissingLevel", "255,0,0,255 | texture update of 1x1 at 0,0 does not fit into level 9 of a texture of 4x4", [](Probe& p) { return drawInto(p, [&] {
             p.fill(p.red, GREEN, 1, 1).level = 9;
             p.drawRed(); }); }},
        {"UploadToMissingFace", "255,255,0,255 | texture update of 4x4 at 0,0 does not fit into level 0 of side 9 of a texture of 4x4", [](Probe& p) { return drawInto(p, [&] {
             p.fill(p.greenCube, WHITE).face = 9;
             p.draw(p.cube, {{"u_texture", p.white}, {"u_cube", p.greenCube}}); }); }},
        {"UploadToSecondFaceOfFlatTexture", "255,0,0,255 | texture update of 4x4 at 0,0 does not fit into level 0 of side 1 of a texture of 4x4", [](Probe& p) { return drawInto(p, [&] {
             p.fill(p.red, GREEN).face = 1;
             p.drawRed(); }); }},
        {"UploadToDestroyedTexture", "255,0,0,255 | upload to a destroyed texture", [](Probe& p) { return drawInto(p, [&] {
             const auto texture = p.createTexture(RED);
             p.destroyTexture(texture);
             p.fill(texture, GREEN);
             p.drawRed(); }); }},
        {"UploadToDepth", "255,0,0,255 | a texture for depth cannot be filled by the game", [](Probe& p) { return drawInto(p, [&] {
             const auto depth = p.defineTexture(SIZE, SIZE, PixelFormat::D24S8, TextureUsage::RENDER_TARGET);
             p.fill(depth, GREEN, SIZE, SIZE);
             p.drawRed(); }); }},

        // ---- targets
        {"DestroyedTarget", "0,0,255,255 | draw to a destroyed texture", [](Probe& p) {
             const auto texture = p.defineTexture(SIZE, SIZE, PixelFormat::RGBA8888, TextureUsage::RENDER_TARGET);
             p.destroyTexture(texture);
             p.beginPass(p.target, &BLUE);
             p.beginPass(texture, &GREEN);
             p.drawRed();
             p.drawRed();
             return p.pixel(); }},
        {"TargetDestroyedWhileDrawnTo", "0,0,255,255 | draw to a destroyed texture", [](Probe& p) {
             const auto texture = p.defineTexture(SIZE, SIZE, PixelFormat::RGBA8888, TextureUsage::RENDER_TARGET);
             p.beginPass(p.target, &BLUE);
             p.beginPass(texture, &GREEN);
             p.drawRed();
             p.destroyTexture(texture);
             p.drawRed();
             return p.pixel(); }},
        {"CubeAsTarget", "255,255,255,255 | this texture cannot be drawn to", [](Probe& p) {
             const auto texture = p.createTexture(WHITE, TextureType::TEXTURE_CUBE);
             p.beginPass(texture, &BLUE);
             p.drawRed();
             return p.pixel(texture, 1, 1); }},
        {"DepthAsColorTarget", "0,0,255,255 | this texture cannot be drawn to", [](Probe& p) {
             const auto depth = p.defineTexture(SIZE, SIZE, PixelFormat::D24S8, TextureUsage::RENDER_TARGET);
             p.beginPass(p.target, &BLUE);
             p.beginPass(depth);
             p.drawRed();
             return p.pixel(); }},
        {"ReadsItsTarget", "0,0,0,255 | a texture cannot be read while it is drawn to", [](Probe& p) { return drawInto(p, [&] { p.draw(p.plain, {{"u_texture", p.target}}); }); }},
        {"SeparateStencil", "255,0,0,255 | depth and stencil have to be the same texture, the one for stencil is used", [](Probe& p) {
             const auto depth = p.defineTexture(SIZE, SIZE, PixelFormat::D24S8, TextureUsage::RENDER_TARGET);
             const auto stencil = p.defineTexture(SIZE, SIZE, PixelFormat::D24S8, TextureUsage::RENDER_TARGET);
             auto& pass = p.beginPass(p.target, &BLUE);
             pass.depth = depth;
             pass.stencil = stencil;
             pass.useDepth = pass.useStencil = 1;
             p.drawRed();
             return p.pixel(); }},
        {"DepthTestWithoutDepth", "255,0,0,255", [](Probe& p) {
             auto& pass = p.beginPass(p.target, &BLUE);
             (void)pass;
             auto& state = Probe::stateOf(p.drawRed());
             state.depthTestEnabled = 1;
             state.depthCompare = CompareFunction::NEVER;
             return p.pixel(); }},
        {"DepthOfThePassBefore", "255,0,0,255", [](Probe& p) {
             // The first pass fills the depth, the second one does not have it, so its test passes.
             const auto depth = p.defineTexture(SIZE, SIZE, PixelFormat::D24S8, TextureUsage::RENDER_TARGET);
             auto& pass = p.beginPass(p.target, &BLUE);
             pass.depth = depth;
             pass.useDepth = pass.clearDepth = 1;
             auto& first = Probe::stateOf(p.draw(p.plain, {{"u_texture", p.green}}));
             first.depthTestEnabled = first.depthWriteEnabled = 1;
             p.beginPass(p.target);
             auto& second = Probe::stateOf(p.drawRed());
             second.depthTestEnabled = 1;
             second.depthCompare = CompareFunction::LESS;
             return p.pixel(); }},
        {"ReadsTheDepthOfThePassBefore", "127,127,127,255", [](Probe& p) {
             const auto depth = p.defineTexture(SIZE, SIZE, PixelFormat::D24S8, TextureUsage::RENDER_TARGET);
             auto& pass = p.beginPass(p.target, &BLUE);
             pass.depth = depth;
             pass.useDepth = pass.clearDepth = 1;
             auto& first = Probe::stateOf(p.draw(p.plain, {{"u_texture", p.green}}));
             first.depthTestEnabled = first.depthWriteEnabled = 1;
             p.beginPass(p.target);
             p.draw(p.plain, {{"u_texture", depth}});
             // 0.5 is in the middle between 127 and 128. A GPU may round it to either.
             const auto result = p.pixel();
             return result == "128,128,128,255" ? "127,127,127,255" : result; }},

        // ---- clears
        {"ClearWithoutDraw", "0,255,0,255", [](Probe& p) {
             p.beginPass(p.target, &GREEN);
             return p.pixel(); }},
        {"ClearTwice", "0,255,0,255", [](Probe& p) {
             p.beginPass(p.target, &RED);
             p.beginPass(p.target, &GREEN);
             return p.pixel(); }},
        {"ClearAfterDraw", "0,255,0,255", [](Probe& p) {
             p.beginPass(p.target, &BLUE);
             p.drawRed();
             p.beginPass(p.target, &GREEN);
             return p.pixel(); }},
        {"ClearThenOtherTarget", "0,255,0,255 255,0,0,255", [](Probe& p) {
             const auto other = p.defineTexture(SIZE, SIZE, PixelFormat::RGBA8888, TextureUsage::RENDER_TARGET);
             p.beginPass(p.target, &GREEN);
             p.beginPass(other, &RED);
             return p.pixel() + " " + p.pixel(other); }},
        {"ClearThenUpload", "0,255,0,255 255,255,255,255", [](Probe& p) {
             p.beginPass(p.target, &GREEN);
             auto& update = p.fill(p.target, WHITE, 2, 2);
             update.wholeLevel = 0;
             return p.pixel() + " " + p.pixel(p.target, 0, 0); }},
        {"TargetRows", "255,0,0,255 0,255,0,255 0,0,255,255", [](Probe& p) {
             // Upload rows from the bottom and check both the subregion and the untouched row.
             p.beginPass(p.target, &BLUE);
             const uint8_t rows[] = {255, 0, 0, 255, 0, 255, 0, 255};
             auto& update = p.upload(p.target, rows, sizeof(rows), 1, 2);
             update.x = 2;
             update.y = 1;
             const auto first = p.pixel(p.target, 2, 1);
             const auto second = p.pixel(p.target, 2, 2);
             return first + " " + second + " " + p.pixel(p.target, 2, SIZE - 2); }},
        {"ReadLowerLeftOfTarget", "255,0,0,255 0,0,255,255", [](Probe& p) {
             // Test the origin independently of texture uploads.
             p.beginPass(p.target, &BLUE);
             auto& state = Probe::stateOf(p.drawRed());
             state.scissorEnabled = 1;
             state.scissorWidth = state.scissorHeight = 4;
             const auto bottom = p.pixel(p.target, 1, 1);
             return bottom + " " + p.pixel(p.target, 1, SIZE - 2); }},
        {"UploadWhileDrawnTo", "0,255,0,255 255,255,255,255 255,0,0,255", [](Probe& p) {
             p.beginPass(p.target, &BLUE);
             p.drawRed();
             auto& update = p.fill(p.target, WHITE, 2, 2);
             update.wholeLevel = 0;
             auto& state = Probe::stateOf(p.draw(p.plain, {{"u_texture", p.green}}));
             state.scissorEnabled = 1;
             state.scissorX = state.scissorY = 4;
             state.scissorWidth = state.scissorHeight = 8;
             return p.pixel() + " " + p.pixel(p.target, 0, 0) + " " + p.pixel(p.target, 14, 14); }},
        {"TargetWithoutContent", "255,0,0,255", [](Probe& p) {
             const auto texture = p.defineTexture(SIZE, SIZE);
             p.beginPass(texture);
             p.drawRed();
             return p.pixel(texture); }},
        {"TargetFilledAfterwards", "255,0,0,255 0,255,0,255", [](Probe& p) {
             const auto texture = p.defineTexture(SIZE, SIZE);
             p.beginPass(texture);
             p.drawRed();
             p.fill(texture, GREEN, SIZE, SIZE);
             p.beginPass(texture);
             auto& state = Probe::stateOf(p.drawRed());
             state.scissorEnabled = 1;
             state.scissorWidth = state.scissorHeight = SIZE / 2 + 2;
             return p.pixel(texture) + " " + p.pixel(texture, SIZE - 1, SIZE - 1); }},
        {"ClearThenRedefine", "0,0,0,0", [](Probe& p) {
             const auto texture = p.defineTexture(SIZE, SIZE, PixelFormat::RGBA8888, TextureUsage::RENDER_TARGET);
             p.beginPass(texture, &GREEN);
             p.defineTexture(SIZE, SIZE, PixelFormat::RGBA8888, TextureUsage::RENDER_TARGET, TextureType::TEXTURE_2D, texture);
             return p.pixel(texture); }},
        {"RedefinedWhileDrawnTo", "255,255,255,255 0,0,0,0", [](Probe& p) {
             const auto texture = p.defineTexture(SIZE, SIZE, PixelFormat::RGBA8888, TextureUsage::RENDER_TARGET);
             p.beginPass(texture, &GREEN);
             p.drawRed();
             p.defineTexture(SIZE * 2, SIZE * 2, PixelFormat::RGBA8888, TextureUsage::RENDER_TARGET, TextureType::TEXTURE_2D, texture);
             p.draw(p.plain, {{"u_texture", p.white}});
             return p.pixel(texture) + " " + p.pixel(texture, 30, 30); }},
        {"ClearIgnoresTheScissor", "0,255,0,255", [](Probe& p) {
             p.beginPass(p.target, &BLUE);
             auto& state = Probe::stateOf(p.drawRed());
             state.scissorEnabled = 1;
             state.scissorWidth = state.scissorHeight = 2;
             state.writeMask = ColorWriteMask::RED;
             p.beginPass(p.target, &GREEN);
             return p.pixel(); }},

        // ---- readback
        {"ReadOutside", "nothing | readback of 4x4 at 2,2 from a texture of 4x4", [](Probe& p) {
             const auto result = p.read(p.red, 2, 2, 4, 4);
             p.run();
             return std::string(result->pixels ? "pixels" : "nothing"); }},
        {"ReadNothing", "nothing | readback of 4x0 at 0,0 from a texture of 4x4", [](Probe& p) {
             const auto result = p.read(p.red, 0, 0, 4, 0, true);
             p.run();
             return std::string(result->pixels ? "pixels" : "nothing"); }},
        {"ReadDestroyedTexture", "nothing | readback of a destroyed texture", [](Probe& p) {
             const auto texture = p.createTexture(RED);
             p.destroyTexture(texture);
             return p.pixel(texture, 1, 1); }},
        {"ReadDepth", "nothing | a texture of this format cannot be read", [](Probe& p) {
             const auto depth = p.defineTexture(SIZE, SIZE, PixelFormat::D24S8, TextureUsage::RENDER_TARGET);
             return p.pixel(depth); }},
        {"CaptureNothing", "nothing", [](Probe& p) {
             auto result = std::make_shared<ReadbackResult>();
             auto& capture = p.push<CaptureScreenCommand>();
             capture.result = result.get();
             p.run();
             return std::string(result->pixels ? "pixels" : "nothing"); }},
    };
    return list;
}

std::string runRule(const Rule& rule)
{
    std::string first, later;
    std::vector<std::string> firstErrors, laterErrors;
    auto& scheduler = backend::Device::getInstance()->scheduler();
    scheduler.runOnExecutor([&] {
        {
            Probe probe;
            first = rule.run(probe);
            firstErrors = probe.takeErrors();
            for (int i = 0; i < 2; ++i)
                later = rule.run(probe);
            laterErrors = probe.takeErrors();
        }
        scheduler.executor().forgetState();
    });
    std::string expected = rule.expected;
    if (Renderer::getActiveRenderBackend() == RenderBackend::OPENGL)
    {
        // What OpenGL draws then depends on the driver.
        if (strcmp(rule.name, "ReadsItsTarget") == 0)
            return firstErrors.size() == 1 ? "" : "it is not reported";
        // Only OpenGL can do this.
        if (strcmp(rule.name, "UploadToDepth") == 0)
            expected = "255,0,0,255";
    }
    std::string text = first;
    for (const auto& error : firstErrors)
        text += " | " + error;
    if (text != expected)
        return text + " instead of " + expected;
    if (later != first)
        return "the first time it is " + first + ", later " + later;
    // Rules that make new objects every time can report them again, but nothing else.
    return laterErrors.size() <= 2 * firstErrors.size() ? "" : "errors are repeated";
}

} // namespace

std::vector<RenderRegression::Case> ExecutorRules::cases()
{
    std::vector<RenderRegression::Case> list;
    for (const auto& rule : rules())
        list.push_back({std::string("Rule") + rule.name, [&rule] { return runRule(rule); }});
    return list;
}
