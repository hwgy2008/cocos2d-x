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

#include "renderer/backend/executor/CommonExecutor.h"
#include "platform/CCGL.h"

#include <unordered_map>

CC_BACKEND_BEGIN

/** Everything a draw needs from buffers, bound with one call. */
struct GLVertexArray
{
    uint32_t layoutId = 0;
    GLuint id = 0;            ///< 0 if the buffer was drawn with this layout only once.
    uint32_t indexBuffer = 0; ///< The serial of the one that is bound to it.
};

struct GLBuffer : CommonBuffer
{
    GLuint id = 0;
    uint32_t serial = 0; ///< Unique, unlike the id and the handle, which can both be used again.
    GLenum target = 0;
    GLenum usage = 0;
    std::vector<GLVertexArray> vertexArrays; ///< One for every layout it is drawn with.
};

struct GLTexture : CommonTexture
{
    GLuint id = 0;
    GLenum target = 0;
    GLint internalFormat = 0;
    GLuint pixelFormat = 0;
    GLenum pixelType = 0;
    uint32_t highestLevel = 0; ///< That the game has filled.
};

struct GLUniform
{
    std::string name;
    GLint location = -1;
    GLenum type = 0;
    GLsizei count = 0;
    uint32_t offset = 0;
    uint32_t size = 0; ///< Bytes of all elements in the uniform buffer, 0 for samplers.
};

struct GLProgram : CommonProgram
{
    GLuint id = 0;
    std::vector<GLUniform> uniforms;
    std::vector<GLint> samplerLocations; ///< Where the driver has them now.
    std::vector<GLint> units;            ///< The texture unit of every element of the samplers.
    std::vector<uint8_t> uploaded; ///< Uniform values the program currently holds.
    bool uploadedValid = false;
    const void* uploadedFrom = nullptr; ///< Where they were in the packet with serial uploadedPacket.
    uint64_t uploadedPacket = 0;
};

struct GLTypes
{
    using Buffer = GLBuffer;
    using Texture = GLTexture;
    using Program = GLProgram;
    struct Traits : CommonTraits
    {
        static constexpr bool ALLOWS_FEEDBACK = true; ///< Games did this with some success, and it cannot be forbidden without a loss.
    };
};

/** Executes packets with OpenGL (ES) 2. Redundant state changes are filtered in one place, this class. */
class GLExecutor final : public CommonExecutor<GLExecutor, GLTypes>
{
public:
    explicit GLExecutor(ExecutorReports& reports);
    ~GLExecutor() override;

    const DeviceCaps& caps() const override { return _caps; }
    void execute(FramePacket& packet) override;
    void finishBeforeSuspend() override;
    void forgetState() override;
    bool canExecute() const override;
    bool inspectProgram(const ProgramSource& source, ProgramReflection& reflection) override;
    void onContextLost() override;

private:
    friend CommonExecutor;

    struct FramebufferKey
    {
        TextureHandle color, depth, stencil;
        bool operator==(const FramebufferKey&) const = default;
    };
    struct Framebuffer
    {
        FramebufferKey key;
        GLuint id = 0;
    };

    // ---- what CommonExecutor asks for

    bool isUsable() const { return true; }
    uint64_t submission() const { return 0; } ///< OpenGL itself knows what is in use.
    void createBuffer(GLBuffer& buffer, const CreateBufferCommand& command);
    bool updateBuffer(GLBuffer& buffer, const UpdateBufferCommand& command);
    void releaseBuffer(BufferHandle handle, GLBuffer& buffer);
    void defineTexture(TextureHandle handle, GLTexture& texture, const CommonTexture& previous, bool isNew);
    void uploadTexture(GLTexture& texture, const UploadTextureCommand& command);
    void applySampler(GLTexture& texture);
    void generateMipmaps(GLTexture& texture);
    void releaseTexture(TextureHandle handle, GLTexture& texture);
    bool createProgram(GLProgram& program, const ProgramSource& source, ProgramReflection& reflection);
    void releaseProgram(ProgramHandle handle, GLProgram& program);
    bool canBeTarget(const GLTexture&) const { return true; } // framebufferFor() asks the driver.
    bool beginPass(const PassTarget& target, GLTexture* color, GLTexture* depthStencil, const PassClear& clear);
    void clearInPass(const PassClear& clear);
    void finishPass(PassEnd) {}
    bool prepareTexture(GLTexture&) { return true; }
    GLTexture& placeholder(bool isCube) { return _placeholders[isCube ? 1 : 0]; }
    void draw(const ResolvedDraw& draw);
    void readTexture(GLTexture& texture, const ReadTextureCommand& command);
    void captureScreen(const CaptureScreenCommand& command);
    void callNative(const NativeCall& call, std::span<GLTexture* const> textures, std::span<GLBuffer* const> buffers);
    void present();
    void setFrameBufferOnly(bool) {}

    // ----

    void queryCaps();
    void invalidateState();

    void bindBuffer(GLenum target, GLuint id);
    void bindVertexArray(GLuint id);
    void deleteVertexArray(const GLVertexArray& vertexArray);
    bool useVertexArray(const ResolvedDraw& draw);
    uint32_t specifyAttributes(const VertexLayoutData& layout);
    /** Binds a texture for draws. The unit does not become the active one if it had the texture already. */
    void bindTexture(uint32_t unit, const GLTexture& texture);
    /** Makes a texture the one that calls like glTexSubImage2D() change, which is that of the active unit. */
    void selectTexture(const GLTexture& texture);
    void useProgram(GLuint id);
    void bindFramebuffer(GLuint id);
    void setSamplerParameters(const GLTexture& texture);
    void setCapability(GLenum capability, bool enabled, int8_t& current);
    void setColorWrite(ColorWriteMask mask);
    void setDepthWrite(bool enabled);
    void applyState(const ResolvedDraw& draw);
    /** Without a layout, the program takes nothing from the buffer. */
    void applyLayout(const VertexLayoutData* layout, BufferHandle handle, const GLBuffer& buffer);
    void applyTextures(const ResolvedDraw& draw);
    void applyUnits(const ResolvedDraw& draw);
    void applyUniforms(GLProgram& program, const DrawCommand& command);
    void drawToAttachments(bool color, bool toWindow);

    void allocateContent(GLTexture& texture);
    /** 0 if the device cannot draw to these textures. */
    GLuint framebufferFor(const PassTarget& target, const GLTexture* color, const GLTexture* depthStencil);
    void forgetFramebuffers(TextureHandle texture);
    /** `hasHighpOutput` only matters for OpenGL ES, see toDriverSource(). Both stages of a program need the same value. */
    GLuint compileShader(GLenum stage, const std::string& source, bool hasHighpOutput, std::string& log);
    bool link(GLProgram& program, const ProgramSource& source, const ProgramReflection* known, ProgramReflection& reflection);
    bool link(GLProgram& program, const ProgramSource& source, bool hasHighpOutput, const ProgramReflection* known, std::string& log);
    /** `known` is what the main thread already knows about the program, from before the context was lost. */
    void reflect(GLProgram& program, const ProgramReflection* known, ProgramReflection& reflection);

    DeviceCaps _caps;
    GLTexture _placeholders[2]; ///< Texture 0 of each kind. It is incomplete and samples as black.

    std::unordered_map<std::string, GLuint> _shaders[2]; ///< By what the driver got, so programs share identical stages.
    std::vector<Framebuffer> _framebuffers;
    GLint _windowFramebuffer = 0;
    int8_t _windowDrawBufferEnabled = -1; ///< See drawToAttachments(). Belongs to the window, so it outlives other framebuffers.
    bool _hasVertexArrays = false;
    uint32_t _createdBuffers = 0;
    bool _hasMaxLevel = false; ///< Whether GL_TEXTURE_MAX_LEVEL is known. OpenGL ES 2 does not have it.

    // What the context currently has. A negative capability or false "valid" flag means unknown.
    struct
    {
        const DrawState* state;       ///< Last applied; only compared, it may belong to a recycled packet.
        uint32_t stateTarget;         ///< The target it was applied for.
        DrawState applied;
        bool appliedValid;
        int8_t scissor, blend, depthTest, stencilTest, cull;
        // Only set when they matter, so they are not what `applied` says. 0 or negative means unknown.
        GLenum frontFace, cullFace, depthCompare;
        GLfloat lineWidth;
        int8_t depthWrite, colorWrite;
        GLuint program, arrayBuffer, elementBuffer, framebuffer;
        bool programValid, arrayBufferValid, elementBufferValid, framebufferValid;
        uint32_t activeUnit;
        GLuint textures[MAX_TEXTURE_UNITS];
        GLenum textureTargets[MAX_TEXTURE_UNITS];
        GLuint vertexArray; ///< 0 is the default one. What follows and elementBuffer describe the default one.
        uint32_t enabledAttributes;
        bool attributesValid;
        uint32_t layoutId;
        BufferHandle layoutBuffer;
        int8_t drawBufferEnabled;
    } _current;
};

CC_BACKEND_END
