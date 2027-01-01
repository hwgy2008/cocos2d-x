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

#include "GLExecutor.h"

#include "NativeRenderContextGL.h"
#include "UtilsGL.h"
#include "renderer/backend/DeviceInfo.h"
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
#include "platform/android/CCWindowSurface-android.h"
#endif

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>

CC_BACKEND_BEGIN

namespace {

constexpr GLenum TEXTURE_MAX_LEVEL = 0x813D; ///< The headers of OpenGL ES 2 do not contain it.
constexpr uint32_t MIN_STREAM_CAPACITY = 4 * 1024;
constexpr uint64_t UNUSED_FRAME_LIMIT = 120; ///< Until a block for streams is freed.

const char* glString(GLenum name)
{
    auto text = reinterpret_cast<const char*>(glGetString(name));
    return text ? text : "";
}

/** What DeviceInfo::getGLESVersion() returns, for the context that is current. */
int glesVersion()
{
    int major = 0, minor = 0;
    return std::sscanf(glString(GL_VERSION), "OpenGL ES %d.%d", &major, &minor) == 2 ? major * 10 + minor : 0;
}

#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
/** Whether the default precision of a shader is highp. If that depends on a condition, the answer is yes even if the condition is not met. */
bool asksForHighp(const std::string& source)
{
    static const std::string STATEMENT = "precision";
    for (auto at = source.find(STATEMENT); at != std::string::npos; at = source.find(STATEMENT, at))
    {
        at += STATEMENT.size();
        char precision[8] = "", type[8] = "";
        if (std::sscanf(source.c_str() + at, " %7[a-z] %7[a-z0-9A-Z]", precision, type) == 2 && !std::strcmp(precision, "highp") && !std::strcmp(type, "float"))
            return true;
    }
    return false;
}

/**
 * What the driver gets for a shader: with default precisions, because some devices require them, and in GLSL ES 3.00 if the output has to be highp.
 *
 * In GLSL ES 1.00 gl_FragColor is always mediump. What a shader calculates with highp is rounded there in the last step, and nothing it can write
 * changes that. Vulkan does not have this limit, so the same shader had other colors than there: on a phone about every tenth pixel of a stretched
 * image differed. In GLSL ES 3.00 the output is an ordinary variable. All that differs for the shaders of the engine and of games are the names below.
 */
std::string toDriverSource(GLenum stage, const std::string& source, bool hasHighpOutput)
{
    const bool isVertex = stage == GL_VERTEX_SHADER;
    const std::string precisions = isVertex ? "precision highp float;\nprecision highp int;\n" : "precision mediump float;\nprecision mediump int;\n";
    if (!hasHighpOutput)
        return "#version 100\n" + precisions + source;

    std::string text = "#version 300 es\n" + precisions;
    text += isVertex ? "#define attribute in\n#define varying out\n" : "#define varying in\nlayout(location = 0) out highp vec4 cc_FragColor;\n";
    text += "#define texture2D texture\n#define texture2DProj textureProj\n#define texture2DLod textureLod\n#define texture2DProjLod textureProjLod\n"
            "#define textureCube texture\n#define textureCubeLod textureLod\n";
    // Not a macro as well, because names that start with "gl_" cannot be defined.
    static const std::string OLD_OUTPUT = "gl_FragColor", OUTPUT = "cc_FragColor";
    std::size_t begin = 0;
    for (auto at = source.find(OLD_OUTPUT); at != std::string::npos; at = source.find(OLD_OUTPUT, begin))
    {
        text.append(source, begin, at - begin).append(OUTPUT);
        begin = at + OLD_OUTPUT.size();
    }
    return text.append(source, begin, std::string::npos);
}
#endif

/** Types that applyUniforms() knows. */
bool isSettable(GLenum type)
{
    switch (type)
    {
        case GL_BOOL:
        case GL_BOOL_VEC2:
        case GL_BOOL_VEC3:
        case GL_BOOL_VEC4:
        case GL_INT:
        case GL_INT_VEC2:
        case GL_INT_VEC3:
        case GL_INT_VEC4:
        case GL_FLOAT:
        case GL_FLOAT_VEC2:
        case GL_FLOAT_VEC3:
        case GL_FLOAT_VEC4:
        case GL_FLOAT_MAT2:
        case GL_FLOAT_MAT3:
        case GL_FLOAT_MAT4:
            return true;
        default:
            return false;
    }
}

void flipRows(unsigned char* pixels, uint32_t width, uint32_t height)
{
    const std::size_t rowBytes = std::size_t(width) * 4;
    for (uint32_t row = 0; row < height / 2; ++row)
        std::swap_ranges(pixels + row * rowBytes, pixels + (row + 1) * rowBytes, pixels + (height - 1 - row) * rowBytes);
}

} // namespace

std::unique_ptr<RenderExecutor> createPlatformExecutor(ExecutorReports& reports)
{
    return std::make_unique<GLExecutor>(reports);
}

GLExecutor::GLExecutor(ExecutorReports& reports)
: CommonExecutor(reports)
{
    _placeholders[0].target = GL_TEXTURE_2D;
    _placeholders[1].target = GL_TEXTURE_CUBE_MAP;
    _placeholders[1].type = TextureType::TEXTURE_CUBE;
    invalidateState();
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &_windowFramebuffer);
    queryCaps();
}

GLExecutor::~GLExecutor()
{
    _buffers.forEach([](GLBuffer& buffer) {
        for (const auto& vertexArray : buffer.vertexArrays)
            glDeleteVertexArrays(1, &vertexArray.id);
        if (!buffer.isStream)
            glDeleteBuffers(1, &buffer.id);
    });
    for (const auto& streams : _streams)
        for (const auto& block : streams.blocks)
            glDeleteBuffers(1, &block.id);
    _textures.forEach([](GLTexture& texture) { glDeleteTextures(1, &texture.id); });
    _programs.forEach([](GLProgram& program) { glDeleteProgram(program.id); });
    for (auto& stage : _shaders)
        for (auto& shader : stage)
            glDeleteShader(shader.second);
    for (auto& framebuffer : _framebuffers)
        glDeleteFramebuffers(1, &framebuffer.id);
}

void GLExecutor::queryCaps()
{
    _caps.vendor = glString(GL_VENDOR);
    _caps.renderer = glString(GL_RENDERER);
    _caps.version = glString(GL_VERSION);
    _caps.glesVersion = glesVersion();
    _caps.extensions = glString(GL_EXTENSIONS);
    const bool isES3 = _caps.glesVersion >= 30; // What was an extension of OpenGL ES 2 is part of it, and the driver need not list it any more.
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &_caps.maxVertexAttributes);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &_caps.maxTextureSize);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &_caps.maxTextureUnits);

    const auto has = [this](const char* extension) { return _caps.extensions.find(extension) != std::string::npos; };
    auto feature = [this](FeatureType type) -> bool& { return _caps.features[static_cast<std::size_t>(type)]; };
#ifdef GL_ETC1_RGB8_OES
    feature(FeatureType::ETC1) = has("GL_OES_compressed_ETC1_RGB8_texture");
#endif
#ifdef GL_EXT_texture_compression_s3tc
    feature(FeatureType::S3TC) = has("GL_EXT_texture_compression_s3tc");
#endif
    feature(FeatureType::ASTC) = has("GL_KHR_texture_compression_astc_ldr") || has("GL_OES_texture_compression_astc");
    feature(FeatureType::ETC2) = isES3 || has("GL_ARB_ES3_compatibility");
    feature(FeatureType::AMD_COMPRESSED_ATC) = has("GL_AMD_compressed_ATC_texture");
    feature(FeatureType::PVRTC) = has("GL_IMG_texture_compression_pvrtc");
#ifdef CC_PLATFORM_PC
    feature(FeatureType::IMG_FORMAT_BGRA8888) = true; // Part of OpenGL 1.2. The name of the feature is an extension of OpenGL ES.
#else
    feature(FeatureType::IMG_FORMAT_BGRA8888) = has("GL_IMG_texture_format_BGRA8888");
#endif
    feature(FeatureType::DISCARD_FRAMEBUFFER) = has("GL_EXT_discard_framebuffer");
    feature(FeatureType::PACKED_DEPTH_STENCIL) = isES3 || has("GL_OES_packed_depth_stencil");
#ifdef CC_PLATFORM_PC
    feature(FeatureType::VAO) = has("vertex_array_object");
#else
    feature(FeatureType::VAO) = isES3 || has("GL_OES_vertex_array_object");
#endif
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32 || CC_TARGET_PLATFORM == CC_PLATFORM_LINUX || CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    // These are pointers, which can be missing although the driver lists the extension.
    _hasVertexArrays = feature(FeatureType::VAO) && glGenVertexArrays && glBindVertexArray && glDeleteVertexArrays;
#endif
    _hasMaxLevel = isES3 || !_caps.glesVersion;
    feature(FeatureType::MAPBUFFER) = has("GL_OES_mapbuffer");
    feature(FeatureType::DEPTH24) = isES3 || has("GL_OES_depth24");
}

void GLExecutor::invalidateState()
{
    std::memset(&_current, 0, sizeof(_current));
    _current.scissor = _current.blend = _current.depthTest = _current.stencilTest = _current.cull = -1;
    _current.drawBufferEnabled = _current.depthWrite = _current.colorWrite = -1;
    _current.activeUnit = UINT32_MAX;
    std::fill(std::begin(_current.textures), std::end(_current.textures), UINT32_MAX);
    _current.vertexArray = UINT32_MAX;
}

void GLExecutor::execute(FramePacket& packet)
{
    // State blocks live in packets; a recycled packet can place a different one at the same address.
    _current.state = nullptr;
    uploadStreams(packet);
    replay(packet);
    finishStreams();
    // Without a render thread other code can use OpenGL next. It expects the framebuffer of the pass, and not to change one of our
    // vertex arrays.
    settlePass();
    bindVertexArray(0);
#if COCOS2D_DEBUG > 0
    if (auto code = glGetError())
        error("OpenGL reported error " + std::to_string(code));
#endif
}

void GLExecutor::forgetState()
{
    // What belongs to a program stays as it is: nobody else knows the names of ours.
    forgetImages();
    const auto framebuffer = _current.framebuffer;
    const bool wasBound = _current.framebufferValid;
    invalidateState();
    if (wasBound)
        bindFramebuffer(framebuffer);
}

void GLExecutor::onContextLost()
{
    // The names became invalid with the context, so there is nothing to delete.
    forgetResources();
    forgetErrors();
    _shaders[0].clear();
    _shaders[1].clear();
    _framebuffers.clear();
    for (auto& streams : _streams)
        streams = {};
    invalidateState();
    _windowDrawBufferEnabled = -1;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &_windowFramebuffer);
    RenderExecutor::onContextLost();
}

bool GLExecutor::canExecute() const
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    return eglGetCurrentContext() != EGL_NO_CONTEXT;
#else
    return true;
#endif
}

void GLExecutor::finishBeforeSuspend()
{
    glFinish();
}

// ---------------------------------------------------------------------------------------------- buffers

void GLExecutor::bindBuffer(GLenum target, GLuint id)
{
    const bool array = target == GL_ARRAY_BUFFER;
    if (!array)
        bindVertexArray(0); // Every vertex array has an index buffer of its own.
    auto& current = array ? _current.arrayBuffer : _current.elementBuffer;
    auto& valid = array ? _current.arrayBufferValid : _current.elementBufferValid;
    if (valid && current == id)
        return;
    glBindBuffer(target, id);
    current = id;
    valid = true;
}

void GLExecutor::createBuffer(GLBuffer& buffer, const CreateBufferCommand& command)
{
    if (buffer.isStream)
        return;
    glGenBuffers(1, &buffer.id);
    buffer.serial = ++_createdBuffers;
    buffer.target = command.type == BufferType::VERTEX ? GL_ARRAY_BUFFER : GL_ELEMENT_ARRAY_BUFFER;
    buffer.usage = command.usage == BufferUsage::STATIC ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW;
}

bool GLExecutor::updateBuffer(GLBuffer& buffer, const UpdateBufferCommand& command)
{
    if (buffer.isStream)
    {
        const auto& streams = this->streams(buffer.type);
        if (command.streamChunk >= streams.used.size())
            return false; // The context was lost while the packet was executed.
        const auto& block = streams.blocks[streams.used[command.streamChunk]];
        buffer.id = block.id;
        buffer.serial = block.serial;
        buffer.start = static_cast<uint32_t>(static_cast<const std::byte*>(command.data) - packet().streamChunks(buffer.type)[command.streamChunk].data);
        return true;
    }

    bindBuffer(buffer.target, buffer.id);
    if (command.replaceAll)
        glBufferData(buffer.target, command.size, command.data, buffer.usage);
    else
        glBufferSubData(buffer.target, command.offset, command.size, command.data);
    return true;
}

void GLExecutor::releaseBuffer(BufferHandle, GLBuffer& buffer)
{
    for (const auto& vertexArray : buffer.vertexArrays)
        deleteVertexArray(vertexArray);
    if (!buffer.isStream)
        deleteBuffer(buffer.id);
}

void GLExecutor::deleteBuffer(GLuint id)
{
    // Deleting unbinds it from the context.
    if (_current.arrayBufferValid && _current.arrayBuffer == id)
        _current.arrayBuffer = 0;
    if (_current.elementBufferValid && _current.elementBuffer == id)
        _current.elementBuffer = 0;
    if (_current.layoutBuffer == id)
        _current.layoutId = 0;
    glDeleteBuffers(1, &id);
}

void GLExecutor::uploadStreams(const FramePacket& packet)
{
    for (const auto type : {BufferType::VERTEX, BufferType::INDEX})
    {
        const GLenum target = type == BufferType::VERTEX ? GL_ARRAY_BUFFER : GL_ELEMENT_ARRAY_BUFFER;
        auto& blocks = streams(type).blocks;
        for (const auto& chunk : packet.streamChunks(type))
        {
            // Giving a buffer another size makes the driver allocate, which can take longer than the copy. So there are few sizes.
            const auto size = static_cast<uint32_t>(chunk.used);
            const auto capacity = std::max(std::bit_ceil(size), MIN_STREAM_CAPACITY);
            auto block = blocks.end();
            for (auto it = blocks.begin(); it != blocks.end(); ++it)
                if (it->lastFrame < frame() && (block == blocks.end() || it->capacity == capacity))
                    block = it;
            if (block == blocks.end())
            {
                block = blocks.insert(block, GLStreamBlock());
                glGenBuffers(1, &block->id);
                block->serial = ++_createdBuffers;
            }
            block->capacity = capacity;
            block->lastFrame = UINT64_MAX; // Until finishStreams() knows it.
            streams(type).used.push_back(block - blocks.begin());

            bindBuffer(target, block->id);
            glBufferData(target, capacity, nullptr, GL_STREAM_DRAW); // The GPU may still read what was in it. This does not wait for it.
            glBufferSubData(target, 0, size, chunk.data);
        }
    }
}

void GLExecutor::finishStreams()
{
    for (auto& streams : _streams)
    {
        // The next packet can go on with the frame that this one has begun, and draw what is in the blocks.
        for (const auto index : streams.used)
            streams.blocks[index].lastFrame = frame();
        streams.used.clear();
        std::erase_if(streams.blocks, [this](const GLStreamBlock& block) {
            if (block.lastFrame + UNUSED_FRAME_LIMIT >= frame())
                return false;
            deleteBuffer(block.id);
            return true;
        });
    }
}

void GLExecutor::deleteVertexArray(const GLVertexArray& vertexArray)
{
    // Deleting the one in use brings back the default one.
    if (_current.vertexArray == vertexArray.id)
        _current.vertexArray = 0;
    glDeleteVertexArrays(1, &vertexArray.id);
}

void GLExecutor::bindVertexArray(GLuint id)
{
    if (!_hasVertexArrays || _current.vertexArray == id)
        return;
    glBindVertexArray(id);
    _current.vertexArray = id;
}

// --------------------------------------------------------------------------------------------- textures

void GLExecutor::bindTexture(uint32_t unit, const GLTexture& texture)
{
    if (_current.textures[unit] == texture.id && _current.textureTargets[unit] == texture.target)
        return;
    if (_current.activeUnit != unit)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        _current.activeUnit = unit;
    }
    glBindTexture(texture.target, texture.id);
    _current.textures[unit] = texture.id;
    _current.textureTargets[unit] = texture.target;
}

void GLExecutor::selectTexture(const GLTexture& texture)
{
    if (_current.activeUnit != 0)
    {
        glActiveTexture(GL_TEXTURE0);
        _current.activeUnit = 0;
    }
    bindTexture(0, texture);
}

void GLExecutor::setSamplerParameters(const GLTexture& texture)
{
    glTexParameteri(texture.target, GL_TEXTURE_MAG_FILTER, UtilsGL::toGLMagFilter(texture.sampler.magFilter));
    glTexParameteri(texture.target, GL_TEXTURE_MIN_FILTER, UtilsGL::toGLMinFilter(texture.sampler.minFilter));
    glTexParameteri(texture.target, GL_TEXTURE_WRAP_S, UtilsGL::toGLAddressMode(texture.sampler.sAddressMode));
    glTexParameteri(texture.target, GL_TEXTURE_WRAP_T, UtilsGL::toGLAddressMode(texture.sampler.tAddressMode));
}

void GLExecutor::defineTexture(TextureHandle handle, GLTexture& texture, const CommonTexture& previous, bool isNew)
{
    // Redefining keeps the GL name, so bindings that refer to it stay correct. Only its kind is fixed.
    if (!isNew && previous.type != texture.type)
    {
        releaseTexture(handle, texture);
        isNew = true;
    }
    if (isNew)
    {
        glGenTextures(1, &texture.id);
        texture.highestLevel = 0;
    }
    // Whether they can be used depends on what is in them.
    forgetFramebuffers(handle);
    texture.target = texture.isCube() ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
    bool compressed = false;
    UtilsGL::toGLTypes(texture.format, texture.internalFormat, texture.pixelFormat, texture.pixelType, compressed);
    selectTexture(texture);
    setSamplerParameters(texture);
}

void GLExecutor::uploadTexture(GLTexture& texture, const UploadTextureCommand& command)
{
    const void* data = command.data;
    std::vector<uint8_t> zeros;
    if (!data && command.size)
    {
        zeros.resize(command.size);
        data = zeros.data();
    }

    selectTexture(texture);
    const GLenum target = texture.isCube() ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + command.face : texture.target;
    if (command.wholeLevel)
    {
        const uint32_t rowBytes = command.width * texture.bitsPerElement / 8;
        const bool mipmapped = texture.sampler.minFilter != SamplerFilter::NEAREST && texture.sampler.minFilter != SamplerFilter::LINEAR;
        const GLint alignment = command.compressed || mipmapped ? 1 : rowBytes % 8 == 0 ? 8
                                                                  : rowBytes % 4 == 0   ? 4
                                                                  : rowBytes % 2 == 0   ? 2
                                                                                        : 1;
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
        if (command.compressed)
            glCompressedTexImage2D(target, command.level, texture.internalFormat, command.width, command.height, 0, command.size, data);
        else
            glTexImage2D(target, command.level, texture.internalFormat, command.width, command.height, 0, texture.pixelFormat, texture.pixelType, data);
    }
    else if (command.compressed)
    {
        glCompressedTexSubImage2D(target, command.level, command.x, command.y, command.width, command.height, texture.internalFormat, command.size, data);
    }
    else
    {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(target, command.level, command.x, command.y, command.width, command.height, texture.pixelFormat, texture.pixelType, data);
    }
    if (command.level > texture.highestLevel)
    {
        // Files can contain fewer mipmaps than there could be. Without this such a texture is incomplete and drawn black.
        texture.highestLevel = command.level;
        if (_hasMaxLevel)
            glTexParameteri(texture.target, TEXTURE_MAX_LEVEL, static_cast<GLint>(command.level));
    }
}

void GLExecutor::applySampler(GLTexture& texture)
{
    selectTexture(texture);
    setSamplerParameters(texture);
}

void GLExecutor::generateMipmaps(GLTexture& texture)
{
    selectTexture(texture);
    glGenerateMipmap(texture.target);
}

void GLExecutor::releaseTexture(TextureHandle handle, GLTexture& texture)
{
    for (uint32_t unit = 0; unit < MAX_TEXTURE_UNITS; ++unit)
        if (_current.textures[unit] == texture.id)
            _current.textures[unit] = 0;
    forgetFramebuffers(handle);
    glDeleteTextures(1, &texture.id);
}

// --------------------------------------------------------------------------------------------- programs

void GLExecutor::useProgram(GLuint id)
{
    if (_current.programValid && _current.program == id)
        return;
    glUseProgram(id);
    _current.program = id;
    _current.programValid = true;
}

GLuint GLExecutor::compileShader(GLenum stage, const std::string& source, bool hasHighpOutput, std::string& log)
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    const std::string text = toDriverSource(stage, source, hasHighpOutput);
#else
    const std::string& text = source;
#endif
    auto& cache = _shaders[stage == GL_VERTEX_SHADER ? 0 : 1];
    auto cached = cache.find(text);
    if (cached != cache.end())
        return cached->second;

    const GLuint shader = glCreateShader(stage);
    const GLchar* sources[] = {text.c_str()};
    glShaderSource(shader, 1, sources, nullptr);
    glCompileShader(shader);
    GLint status = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status)
    {
        GLint length = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
        std::string problem(std::max(length, 1), '\0');
        glGetShaderInfoLog(shader, length, nullptr, problem.data());
        log += "failed to compile shader: " + std::string(problem.c_str()) + "\n" + source;
        glDeleteShader(shader);
        return 0;
    }
    cache.emplace(text, shader);
    return shader;
}

bool GLExecutor::link(GLProgram& program, const ProgramSource& source, const ProgramReflection* known, ProgramReflection& reflection)
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    // The version is asked for here and not kept, because a program can also be inspected in a temporary context before there is a real one.
    if (asksForHighp(source.fragment) && glesVersion() >= 30)
    {
        std::string problem;
        if (link(program, source, true, known, problem))
            return true;
        // The shader has something that is not allowed any more, such as a variable called "sample". It still works in its own language.
        CCLOG("cocos2d: a shader asks for highp, but its colors are rounded to mediump, because it is not valid in GLSL ES 3.00: %s", problem.c_str());
    }
#endif
    return link(program, source, false, known, reflection.log);
}

bool GLExecutor::link(GLProgram& program, const ProgramSource& source, bool hasHighpOutput, const ProgramReflection* known, std::string& log)
{
    const GLuint vertex = compileShader(GL_VERTEX_SHADER, source.vertex, hasHighpOutput, log);
    const GLuint fragment = compileShader(GL_FRAGMENT_SHADER, source.fragment, hasHighpOutput, log);
    if (!vertex || !fragment)
        return false;

    program.id = glCreateProgram();
    glAttachShader(program.id, vertex);
    glAttachShader(program.id, fragment);
    // Vertex layouts name attributes by the locations of the first time.
    if (known)
        for (const auto& attribute : known->attributes)
            glBindAttribLocation(program.id, attribute.location, attribute.attributeName.c_str());
    glLinkProgram(program.id);
    GLint status = 0;
    glGetProgramiv(program.id, GL_LINK_STATUS, &status);
    if (!status)
    {
        GLint length = 0;
        glGetProgramiv(program.id, GL_INFO_LOG_LENGTH, &length);
        std::string text(std::max(length, 1), '\0');
        glGetProgramInfoLog(program.id, length, nullptr, text.data());
        log += "failed to link program: " + std::string(text.c_str());
        glDeleteProgram(program.id);
        program.id = 0;
        return false;
    }
    return true;
}

bool GLExecutor::createProgram(GLProgram& program, const ProgramSource& source, ProgramReflection& reflection)
{
    // After the context was lost the main thread keeps using the locations and offsets it already knows.
    const auto known = reflection.linked ? &reflection : nullptr;
    ProgramReflection discarded;
    auto& result = known ? discarded : reflection;
    if (!link(program, source, known, result))
    {
        error(result.log);
        return false;
    }
    reflect(program, known, result);
    return true;
}

bool GLExecutor::inspectProgram(const ProgramSource& source, ProgramReflection& reflection)
{
    const auto inspect = [&] {
        GLProgram program;
        if (!link(program, source, nullptr, reflection))
            return;
        reflect(program, nullptr, reflection);
        glDeleteProgram(program.id);
    };
    if (canExecute())
    {
        inspect();
        return true;
    }
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    // Shaders of another context are of no use later.
    decltype(_shaders) shaders;
    std::swap(_shaders, shaders);
    const bool isInspected = WindowSurface::runWithTemporaryContext(inspect);
    std::swap(_shaders, shaders);
    return isInspected;
#else
    return false;
#endif
}

void GLExecutor::reflect(GLProgram& program, const ProgramReflection* known, ProgramReflection& reflection)
{
    GLint count = 0;
    char name[256 + 1];
    glGetProgramiv(program.id, GL_ACTIVE_UNIFORMS, &count);
    uint32_t offset = 0;
    for (GLint i = 0; i < count; ++i)
    {
        GLsizei length = 0;
        GLUniform uniform;
        glGetActiveUniform(program.id, i, sizeof(name) - 1, &length, &uniform.count, &uniform.type, name);
        name[length] = '\0';
        bool isArray = false;
        if (auto bracket = std::strrchr(name, '['))
        {
            *bracket = '\0';
            isArray = true;
        }
        uniform.name = name;
        uniform.location = glGetUniformLocation(program.id, name);
        const auto elementSize = static_cast<uint32_t>(UtilsGL::getGLDataTypeSize(uniform.type));
        uniform.size = elementSize * uniform.count;
        uniform.offset = elementSize ? offset : 0;
        GLint knownLocation = uniform.location;
        if (known)
        {
            const auto info = std::find_if(known->vertexUniforms.begin(), known->vertexUniforms.end(), [&uniform](const auto& item) { return item.first == uniform.name; });
            if (info != known->vertexUniforms.end())
            {
                uniform.offset = info->second.bufferOffset;
                knownLocation = info->second.location;
            }
        }
        if (uniform.type == GL_SAMPLER_2D || uniform.type == GL_SAMPLER_CUBE)
        {
            program.samplerLocations.push_back(uniform.location);
            program.units.insert(program.units.end(), uniform.count, 0); // What a program starts with.
            program.addSampler(ShaderStage::VERTEX, knownLocation, static_cast<uint32_t>(uniform.count), uniform.type == GL_SAMPLER_CUBE);
        }
        else if (!isSettable(uniform.type))
        {
            error("uniform " + uniform.name + " has an unsupported type");
        }
        offset += uniform.size;

        UniformInfo info;
        info.count = uniform.count;
        info.location = uniform.location;
        info.type = uniform.type;
        info.isArray = isArray;
        info.size = elementSize;
        info.bufferOffset = uniform.offset;
        reflection.vertexUniforms.emplace_back(uniform.name, info);

        program.uniforms.push_back(std::move(uniform));
    }
    reflection.vertexUniformBytes = offset;
    program.uploaded.assign(offset, 0);

    glGetProgramiv(program.id, GL_ACTIVE_ATTRIBUTES, &count);
    for (GLint i = 0; i < count; ++i)
    {
        GLsizei length = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveAttrib(program.id, i, sizeof(name) - 1, &length, &size, &type, name);
        name[length] = '\0';
        AttributeBindInfo attribute;
        attribute.attributeName = name;
        attribute.location = glGetAttribLocation(program.id, name);
        attribute.type = type;
        attribute.size = UtilsGL::getGLDataTypeSize(type) * size;
        reflection.attributes.push_back(std::move(attribute));
    }
    reflection.linked = true;
}

void GLExecutor::releaseProgram(ProgramHandle, GLProgram& program)
{
    if (_current.program == program.id)
        _current.programValid = false;
    glDeleteProgram(program.id);
}

void GLExecutor::applyTextures(const ResolvedDraw& draw)
{
    if (draw.hasSameImages)
        return;
    const auto units = draw.program.units.data();
    bool hasNewUnits = false;
    for (std::size_t i = 0; i < draw.images.size(); ++i)
    {
        const auto& image = draw.images[i];
        bindTexture(image.unit, *image.texture);
        hasNewUnits |= units[i] != static_cast<GLint>(image.unit);
    }
    if (hasNewUnits)
        applyUnits(draw);
}

void GLExecutor::applyUnits(const ResolvedDraw& draw)
{
    auto& program = draw.program;
    for (std::size_t i = 0; i < draw.images.size(); ++i)
        program.units[i] = static_cast<GLint>(draw.images[i].unit);
    for (std::size_t i = 0; i < program.samplers.size(); ++i)
        glUniform1iv(program.samplerLocations[i], static_cast<GLsizei>(program.samplers[i].count), &program.units[program.samplers[i].first]);
}

void GLExecutor::applyUniforms(GLProgram& program, const DrawCommand& command)
{
    // Draws with the same values share one copy of them.
    if (program.uploadedValid && program.uploadedFrom == command.vertexUniforms && program.uploadedPacket == packet().serial)
        return;
    const auto values = static_cast<const uint8_t*>(command.vertexUniforms);
    for (const auto& uniform : program.uniforms)
    {
        if (!uniform.size)
            continue;
        const uint8_t* value = values + uniform.offset;
        uint8_t* uploaded = program.uploaded.data() + uniform.offset;
        if (program.uploadedValid && std::memcmp(uploaded, value, uniform.size) == 0)
            continue;
        std::memcpy(uploaded, value, uniform.size);

        const auto ints = reinterpret_cast<const GLint*>(value);
        const auto floats = reinterpret_cast<const GLfloat*>(value);
        switch (uniform.type)
        {
            case GL_INT:
            case GL_BOOL:
                glUniform1iv(uniform.location, uniform.count, ints);
                break;
            case GL_INT_VEC2:
            case GL_BOOL_VEC2:
                glUniform2iv(uniform.location, uniform.count, ints);
                break;
            case GL_INT_VEC3:
            case GL_BOOL_VEC3:
                glUniform3iv(uniform.location, uniform.count, ints);
                break;
            case GL_INT_VEC4:
            case GL_BOOL_VEC4:
                glUniform4iv(uniform.location, uniform.count, ints);
                break;
            case GL_FLOAT:
                glUniform1fv(uniform.location, uniform.count, floats);
                break;
            case GL_FLOAT_VEC2:
                glUniform2fv(uniform.location, uniform.count, floats);
                break;
            case GL_FLOAT_VEC3:
                glUniform3fv(uniform.location, uniform.count, floats);
                break;
            case GL_FLOAT_VEC4:
                glUniform4fv(uniform.location, uniform.count, floats);
                break;
            case GL_FLOAT_MAT2:
                glUniformMatrix2fv(uniform.location, uniform.count, GL_FALSE, floats);
                break;
            case GL_FLOAT_MAT3:
                glUniformMatrix3fv(uniform.location, uniform.count, GL_FALSE, floats);
                break;
            case GL_FLOAT_MAT4:
                glUniformMatrix4fv(uniform.location, uniform.count, GL_FALSE, floats);
                break;
            default:
                break; // Reported by reflect().
        }
    }
    program.uploadedValid = true;
    program.uploadedFrom = command.vertexUniforms;
    program.uploadedPacket = packet().serial;
}

// ----------------------------------------------------------------------------------------------- passes

void GLExecutor::bindFramebuffer(GLuint id)
{
    if (_current.framebufferValid && _current.framebuffer == id)
        return;
    glBindFramebuffer(GL_FRAMEBUFFER, id);
    _current.framebuffer = id;
    _current.framebufferValid = true;
    _current.drawBufferEnabled = id == static_cast<GLuint>(_windowFramebuffer) ? _windowDrawBufferEnabled : -1; // It belongs to the framebuffer.
}

void GLExecutor::allocateContent(GLTexture& texture)
{
    // OpenGL only knows the size of a texture once it is filled.
    UploadTextureCommand command{};
    command.width = texture.width;
    command.height = texture.height;
    command.size = static_cast<uint32_t>(rules::imageBytes(texture.format, texture.width, texture.height));
    command.wholeLevel = 1;
    uploadTexture(texture, command);
}

GLuint GLExecutor::framebufferFor(const PassTarget& target, const GLTexture* color, const GLTexture* depthStencil)
{
    const FramebufferKey key{target.color, target.depth, target.stencil};
    for (const auto& framebuffer : _framebuffers)
        if (framebuffer.key == key)
            return framebuffer.id;

    Framebuffer framebuffer{key, 0};
    glGenFramebuffers(1, &framebuffer.id);
    bindFramebuffer(framebuffer.id);
    if (color)
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color->id, 0);
    if (target.usesDepth)
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthStencil->id, 0);
    if (target.usesStencil)
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_TEXTURE_2D, depthStencil->id, 0);
    drawToAttachments(color != nullptr, false);
    const auto status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
    {
        errorOnce("this device cannot draw to a texture of the format " + std::to_string(static_cast<int>(color ? color->format : depthStencil->format)) + (color && depthStencil ? " with depth or stencil" : "") + ", status " + std::to_string(status));
        glDeleteFramebuffers(1, &framebuffer.id);
        _current.framebufferValid = false;
        return 0;
    }
    _framebuffers.push_back(framebuffer);
    return framebuffer.id;
}

void GLExecutor::forgetFramebuffers(TextureHandle texture)
{
    std::erase_if(_framebuffers, [&](const Framebuffer& framebuffer) {
        if (framebuffer.key.color != texture && framebuffer.key.depth != texture && framebuffer.key.stencil != texture)
            return false;
        if (_current.framebuffer == framebuffer.id)
            _current.framebufferValid = false;
        glDeleteFramebuffers(1, &framebuffer.id);
        return true;
    });
}

void GLExecutor::drawToAttachments(bool color, bool toWindow)
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32 || CC_TARGET_PLATFORM == CC_PLATFORM_LINUX
    // Desktop OpenGL reports a framebuffer without color attachment as incomplete unless told not to draw to it.
    if (_current.drawBufferEnabled == static_cast<int8_t>(color))
        return;
    // The platform code can have bound another framebuffer than the one of the window system.
    const GLenum buffer = !color ? GL_NONE : toWindow && !_windowFramebuffer ? GL_BACK
                                                                             : GL_COLOR_ATTACHMENT0;
    glDrawBuffer(buffer);
    glReadBuffer(buffer);
    _current.drawBufferEnabled = color;
    if (toWindow)
        _windowDrawBufferEnabled = color;
#endif
}

bool GLExecutor::beginPass(const PassTarget& target, GLTexture* color, GLTexture* depthStencil, const PassClear& clear)
{
    if (target.isWindow)
    {
        bindFramebuffer(static_cast<GLuint>(_windowFramebuffer));
    }
    else
    {
        for (const auto texture : {color, depthStencil})
            if (texture && !texture->isFilled)
                allocateContent(*texture);
        const auto framebuffer = framebufferFor(target, color, depthStencil);
        if (!framebuffer)
            return false;
        bindFramebuffer(framebuffer);
    }
    drawToAttachments(target.isWindow || color, target.isWindow);
    clearInPass(clear);
    return true;
}

void GLExecutor::clearInPass(const PassClear& clear)
{
    const GLbitfield mask = (clear.color ? GL_COLOR_BUFFER_BIT : 0) | (clear.depth ? GL_DEPTH_BUFFER_BIT : 0) | (clear.stencil ? GL_STENCIL_BUFFER_BIT : 0);
    if (!mask)
        return;

    // A clear covers the whole attachment. OpenGL would restrict it by the scissor and write masks of the last draw.
    // Everything else stays as it is, so the next draw only has to set what it needs differently.
    setCapability(GL_SCISSOR_TEST, false, _current.scissor);
    if (clear.color)
    {
        setColorWrite(ColorWriteMask::ALL);
        glClearColor(clear.colorValue[0], clear.colorValue[1], clear.colorValue[2], clear.colorValue[3]);
    }
    if (clear.depth)
    {
        setDepthWrite(true);
        glClearDepth(clear.depthValue);
    }
    if (clear.stencil)
    {
        glStencilMask(~0u);
        _current.applied.stencilFront.writeMask = _current.applied.stencilBack.writeMask = ~0u;
        glClearStencil(static_cast<GLint>(clear.stencilValue));
    }
    glClear(mask);
    _current.state = nullptr;
}

void GLExecutor::setCapability(GLenum capability, bool enabled, int8_t& current)
{
    if (current == static_cast<int8_t>(enabled))
        return;
    enabled ? glEnable(capability) : glDisable(capability);
    current = enabled;
}

void GLExecutor::setColorWrite(ColorWriteMask mask)
{
    if (_current.colorWrite == static_cast<int8_t>(mask))
        return;
    const auto writes = [mask](ColorWriteMask channel) { return static_cast<GLboolean>((static_cast<uint32_t>(mask) & static_cast<uint32_t>(channel)) != 0); };
    glColorMask(writes(ColorWriteMask::RED), writes(ColorWriteMask::GREEN), writes(ColorWriteMask::BLUE), writes(ColorWriteMask::ALPHA));
    _current.colorWrite = static_cast<int8_t>(mask);
}

void GLExecutor::setDepthWrite(bool enabled)
{
    if (_current.depthWrite == static_cast<int8_t>(enabled))
        return;
    glDepthMask(enabled ? GL_TRUE : GL_FALSE);
    _current.depthWrite = enabled;
}

void GLExecutor::applyState(const ResolvedDraw& draw)
{
    const auto& next = *draw.command.state;
    if (_current.state == &next && _current.stateTarget == passes().targetId())
        return;
    const bool testsDepth = draw.testsDepth(), testsStencil = draw.testsStencil();
    const auto& old = _current.applied;
    const bool all = !_current.appliedValid;
    const auto changed = [all](const auto&... pairs) { return all || (... || (pairs.first != pairs.second)); };
#define CC_CHANGED(field) std::make_pair(old.field, next.field)

    if (changed(CC_CHANGED(viewportX), CC_CHANGED(viewportY), CC_CHANGED(viewportWidth), CC_CHANGED(viewportHeight)))
        glViewport(next.viewportX, next.viewportY, next.viewportWidth, next.viewportHeight);

    setCapability(GL_SCISSOR_TEST, next.scissorEnabled != 0, _current.scissor);
    if (next.scissorEnabled && changed(CC_CHANGED(scissorEnabled), CC_CHANGED(scissorX), CC_CHANGED(scissorY), CC_CHANGED(scissorWidth), CC_CHANGED(scissorHeight)))
        glScissor(static_cast<GLint>(next.scissorX), static_cast<GLint>(next.scissorY), static_cast<GLsizei>(next.scissorWidth), static_cast<GLsizei>(next.scissorHeight));

    const auto set = [](auto function, auto value, auto& current) {
        if (current == value)
            return;
        function(value);
        current = value;
    };
    setCapability(GL_CULL_FACE, next.cullMode != CullMode::NONE, _current.cull);
    if (next.cullMode != CullMode::NONE)
    {
        set([](GLenum value) { glFrontFace(value); }, UtilsGL::toGLFrontFace(next.winding), _current.frontFace);
        set([](GLenum value) { glCullFace(value); }, UtilsGL::toGLCullMode(next.cullMode), _current.cullFace);
    }

    setCapability(GL_BLEND, next.blendEnabled != 0, _current.blend);
    if (next.blendEnabled)
    {
        if (changed(CC_CHANGED(blendEnabled), CC_CHANGED(rgbBlendOperation), CC_CHANGED(alphaBlendOperation)))
            glBlendEquationSeparate(UtilsGL::toGLBlendOperation(next.rgbBlendOperation), UtilsGL::toGLBlendOperation(next.alphaBlendOperation));
        if (changed(CC_CHANGED(blendEnabled), CC_CHANGED(sourceRGBBlendFactor), CC_CHANGED(destinationRGBBlendFactor), CC_CHANGED(sourceAlphaBlendFactor), CC_CHANGED(destinationAlphaBlendFactor)))
            glBlendFuncSeparate(UtilsGL::toGLBlendFactor(next.sourceRGBBlendFactor), UtilsGL::toGLBlendFactor(next.destinationRGBBlendFactor),
                UtilsGL::toGLBlendFactor(next.sourceAlphaBlendFactor), UtilsGL::toGLBlendFactor(next.destinationAlphaBlendFactor));
    }
    setColorWrite(draw.writesColor() ? next.writeMask : ColorWriteMask::NONE);

    // Without the test the depth is not written either.
    setCapability(GL_DEPTH_TEST, testsDepth, _current.depthTest);
    if (testsDepth)
    {
        setDepthWrite(next.depthWriteEnabled != 0);
        set([](GLenum value) { glDepthFunc(value); }, UtilsGL::toGLComareFunction(next.depthCompare), _current.depthCompare);
    }
#undef CC_CHANGED

    setCapability(GL_STENCIL_TEST, testsStencil, _current.stencilTest);
    if (testsStencil)
    {
        const bool force = all || !old.stencilTestEnabled;
        const auto side = [force](GLenum face, const DrawState::Stencil& before, const DrawState::Stencil& after) {
            if (force || before.compare != after.compare || before.reference != after.reference || before.readMask != after.readMask)
                glStencilFuncSeparate(face, UtilsGL::toGLComareFunction(after.compare), static_cast<GLint>(after.reference), after.readMask);
            if (force || before.stencilFail != after.stencilFail || before.depthFail != after.depthFail || before.pass != after.pass)
                glStencilOpSeparate(face, UtilsGL::toGLStencilOperation(after.stencilFail), UtilsGL::toGLStencilOperation(after.depthFail), UtilsGL::toGLStencilOperation(after.pass));
            if (force || before.writeMask != after.writeMask)
                glStencilMaskSeparate(face, after.writeMask);
        };
        side(GL_FRONT, old.stencilFront, next.stencilFront);
        side(GL_BACK, old.stencilBack, next.stencilBack);
    }

    _current.applied = next;
    _current.applied.stencilTestEnabled = testsStencil;
    _current.appliedValid = true;
    _current.state = &next;
    _current.stateTarget = passes().targetId();
}

uint32_t GLExecutor::specifyAttributes(const VertexLayoutData& layout, uint32_t start)
{
    uint32_t used = 0;
    for (uint32_t i = 0; i < layout.attributeCount; ++i)
    {
        const auto& attribute = layout.attributes[i];
        used |= 1u << attribute.index;
        glVertexAttribPointer(attribute.index, UtilsGL::getGLAttributeSize(attribute.format), UtilsGL::toGLAttributeType(attribute.format),
            attribute.normalized ? GL_TRUE : GL_FALSE, layout.stride, reinterpret_cast<const void*>(static_cast<uintptr_t>(start) + attribute.offset));
    }
    return used;
}

bool GLExecutor::useVertexArray(const ResolvedDraw& draw)
{
    const auto& command = draw.command;
    const auto& layout = *command.layout;
    auto& buffer = draw.vertexBuffer;
    // As long as draws use the same buffer, the default one does not need any call. Streams have most of their draws like that.
    if (!_hasVertexArrays || buffer.isStream || hasLayout(layout, buffer.id, 0))
        return false;
    const auto known = std::find_if(buffer.vertexArrays.begin(), buffer.vertexArrays.end(), [&](const GLVertexArray& vertexArray) { return vertexArray.layoutId == layout.id; });
    if (known == buffer.vertexArrays.end())
    {
        // Many buffers are only drawn once.
        buffer.vertexArrays.push_back({layout.id});
        return false;
    }

    if (known->id)
    {
        bindVertexArray(known->id);
    }
    else
    {
        glGenVertexArrays(1, &known->id);
        bindVertexArray(known->id);
        bindBuffer(GL_ARRAY_BUFFER, buffer.id);
        const uint32_t used = specifyAttributes(layout, 0);
        for (uint32_t index = 0; index < MAX_VERTEX_ATTRIBUTES; ++index)
            if (used & (1u << index))
                glEnableVertexAttribArray(index);
    }
    // The same vertices can be drawn with any number of index buffers, a model has one for every part. Changing it takes one
    // call, as binding another vertex array would.
    if (draw.indexBuffer && known->indexBuffer != draw.indexBuffer->serial)
    {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, draw.indexBuffer->id); // Not bindBuffer(), which is about the default one.
        known->indexBuffer = draw.indexBuffer->serial;
    }
    return true;
}

bool GLExecutor::hasLayout(const VertexLayoutData& layout, GLuint buffer, uint32_t start) const
{
    return _current.layoutId == layout.id && _current.layoutBuffer == buffer && _current.layoutStart == start;
}

void GLExecutor::applyLayout(const VertexLayoutData* layout, GLuint buffer, uint32_t start)
{
    if (layout && hasLayout(*layout, buffer, start))
        return;
    uint32_t enabled = 0;
    if (layout)
    {
        bindBuffer(GL_ARRAY_BUFFER, buffer);
        enabled = specifyAttributes(*layout, start);
    }
    const uint32_t changed = _current.attributesValid ? enabled ^ _current.enabledAttributes : ~0u;
    for (uint32_t index = 0; index < MAX_VERTEX_ATTRIBUTES; ++index)
    {
        if (!(changed & (1u << index)) || index >= static_cast<uint32_t>(_caps.maxVertexAttributes))
            continue;
        enabled & (1u << index) ? glEnableVertexAttribArray(index) : glDisableVertexAttribArray(index);
    }
    _current.enabledAttributes = enabled;
    _current.attributesValid = true;
    _current.layoutId = layout ? layout->id : 0;
    _current.layoutBuffer = buffer;
    _current.layoutStart = start;
}

void GLExecutor::draw(const ResolvedDraw& draw)
{
    const auto& command = draw.command;
    uint32_t start = draw.vertexBuffer.start, firstVertex = command.start;
    if (start && command.layout && command.layout->stride && !draw.indexBuffer)
    {
        // Streams that share a block can all have the same attributes, if the draws begin at different vertices instead.
        firstVertex += start / command.layout->stride;
        start %= command.layout->stride;
    }
    applyState(draw);
    useProgram(draw.program.id);
    const bool hasVertexArray = command.layout && useVertexArray(draw);
    if (!hasVertexArray)
    {
        bindVertexArray(0);
        applyLayout(command.layout, draw.vertexBuffer.id, start);
    }
    applyTextures(draw);
    applyUniforms(draw.program, command);

    const GLenum primitive = UtilsGL::toGLPrimitiveType(command.primitive);
    const float lineWidth = command.state->lineWidth > 0.0f ? command.state->lineWidth : 1.0f;
    if ((primitive == GL_LINES || primitive == GL_LINE_STRIP || primitive == GL_LINE_LOOP) && _current.lineWidth != lineWidth)
    {
        glLineWidth(lineWidth);
        _current.lineWidth = lineWidth;
    }
    if (draw.indexBuffer)
    {
        if (!hasVertexArray)
            bindBuffer(GL_ELEMENT_ARRAY_BUFFER, draw.indexBuffer->id);
        glDrawElements(primitive, draw.count, UtilsGL::toGLIndexType(command.indexFormat), reinterpret_cast<const void*>(static_cast<uintptr_t>(draw.indexBuffer->start) + command.start));
    }
    else
    {
        glDrawArrays(primitive, firstVertex, draw.count);
    }
}

// ------------------------------------------------------------------------------- readback, native, present

void GLExecutor::readTexture(GLTexture& texture, const ReadTextureCommand& command)
{
    GLuint framebuffer = 0;
    glGenFramebuffers(1, &framebuffer);
    const auto previous = _current.framebuffer;
    const bool previousValid = _current.framebufferValid;
    bindFramebuffer(framebuffer);
    const GLenum target = texture.isCube() ? GL_TEXTURE_CUBE_MAP_POSITIVE_X : GL_TEXTURE_2D;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, texture.id, 0);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        errorOnce("a texture of this format cannot be read"); // What is read then are bytes of other things.
    else if (auto pixels = allocatePixels(command.width, command.height))
    {
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(command.x, command.y, command.width, command.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.get());
        if (command.flip)
            flipRows(pixels.get(), command.width, command.height);
        command.result->width = command.width;
        command.result->height = command.height;
        command.result->pixels = std::move(pixels);
    }
    if (previousValid)
        bindFramebuffer(previous);
    else
        _current.framebufferValid = false; // The next framebuffer can get the name that is deleted here.
    glDeleteFramebuffers(1, &framebuffer);
}

void GLExecutor::captureScreen(const CaptureScreenCommand& command)
{
    auto pixels = allocatePixels(command.width, command.height);
    if (!pixels)
        return;
    bindFramebuffer(_windowFramebuffer);
    drawToAttachments(true, true); // also chooses what is read from
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, command.width, command.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.get());
    flipRows(pixels.get(), command.width, command.height);
    command.result->width = command.width;
    command.result->height = command.height;
    command.result->pixels = std::move(pixels);
}

void GLExecutor::callNative(const NativeCall& call, std::span<GLTexture* const> textures, std::span<GLBuffer* const> buffers)
{
    std::vector<GLuint> textureNames, bufferNames;
    for (const auto texture : textures)
        textureNames.push_back(texture ? texture->id : 0);
    for (const auto buffer : buffers)
        bufferNames.push_back(buffer ? buffer->id : 0);
    openPass();
    bindVertexArray(0);
    call.execute(NativeRenderContextGL(_current.framebuffer, std::move(textureNames), std::move(bufferNames)));

    forgetState();
}

void GLExecutor::present()
{
    if (_surface && !_surface->present())
        onContextLost();
}

CC_BACKEND_END
