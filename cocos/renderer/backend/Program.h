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

#include "Macros.h"
#include "base/CCRef.h"
#include "platform/CCPlatformMacros.h"
#include "Types.h"
#include "DeviceResource.h"
#include "Handle.h"

#include <memory>
#include <string>
#include <vector>
#include <unordered_map>

CC_BACKEND_BEGIN

class FramePacket;
class VertexLayout;

struct ProgramReflection;
struct ProgramSource;

/**
 * @addtogroup _backend
 * @{
 */


/**
 * A program. Creating one does not wait for the compiler; the first question about its uniforms or attributes does.
 */
class CC_DLL Program : public Ref, private DeviceResource
{
public:
    /**
     * Get engine built-in program.
     * @param type Specifies the built-in program type.
     */
    static Program* getBuiltinProgram(ProgramType type);

    /**
     * Get uniform location by name.
     * @param uniform Specifies the uniform name.
     * @return The uniform location.
     */
    UniformLocation getUniformLocation(const std::string& uniform) const;

    /**
     * Get uniform location by engine built-in uniform enum name.
     * @param name Specifies the engine built-in uniform enum name.
     * @return The uniform location.
     */
    UniformLocation getUniformLocation(backend::Uniform name) const;

    /**
     * Get attribute location by attribute name.
     * @param name Specifies the attribute name.
     * @return The attribute location.
     */
    int getAttributeLocation(const std::string& name) const;

    /**
     * Get attribute location by engine built-in attribute enum name.
     * @param name Specifies the engine built-in attribute enum name.
     * @return The attribute location.
     */
    int getAttributeLocation(backend::Attribute name) const;

    /**
     * Get maximum vertex location.
     * @return Maximum vertex locaiton.
     */
    int getMaxVertexLocation() const;

    /**
     * Get maximum fragment location.
     * @return Maximum fragment location.
     */
    int getMaxFragmentLocation() const;

    /**
     * Get active vertex attributes.
     * @return Active vertex attributes. key is active attribute name, Value is corresponding attribute info.
     */
    const std::unordered_map<std::string, AttributeBindInfo>& getActiveAttributes() const;

    /**
     * Get vertex shader.
     * @return Vertex shader.
     */
    const std::string& getVertexShader() const { return _vertexShader; }

    /**
     * Get fragment shader.
     * @ Fragment shader.
     */
    const std::string& getFragmentShader() const { return _fragmentShader; }

    /**
     * Get engine built-in program type.
     * @return The built-in program type.
     */
    ProgramType getProgramType() const { return _programType; }

    /**
     * Get uniform buffer size in bytes that can hold all the uniforms.
     * @param stage Specifies the shader stage. The symbolic constant can be either VERTEX or FRAGMENT.
     * @return The uniform buffer size in bytes.
     */
    std::size_t getUniformBufferSize(ShaderStage stage) const;

    /**
     * Get a uniformInfo in given location from the specific shader stage.
     * @param stage Specifies the shader stage. The symbolic constant can be either VERTEX or FRAGMENT.
     * @param location Specifies the uniform locaion.
     * @return The uniformInfo.
     */
    const UniformInfo& getActiveUniformInfo(ShaderStage stage, int location) const;

    /**
     * Get all uniformInfos.
     * @return The uniformInfos.
     */
    const std::unordered_map<std::string, UniformInfo>& getAllActiveUniformInfo(ShaderStage stage) const;

    /**
     * True when vertex and fragment stage have their own uniform buffers and texture bindings, as on Metal.
     * Otherwise all uniforms belong to the vertex stage, as on OpenGL.
     */
    bool hasSeparateStages() const;

    /// False when compiling or linking failed; the reason has been logged. Draws with such a program are skipped.
    bool isValid() const;

    /// Names the program in recorded commands.
    ProgramHandle getHandle() const { return _handle; }

    /**
     * Copies the uniform values of a draw into the packet being recorded. Most draws with a program pass the same
     * values as the draw before, such as the projection matrix, and then share its copy.
     * @param contentId Stands for all of the values if it is not 0, see ProgramState::setSharedUniform().
     * @return nullptr when memory is exhausted.
     */
    const void* shareUniforms(FramePacket& packet, const void* values, std::size_t size, uint32_t contentId);

    /// The layout all sprites that use the program share, nullptr until the first one has filled it. See ProgramState::shareVertexLayout().
    std::shared_ptr<VertexLayout>& spriteLayout() { return _spriteLayout; }

private:
    friend class Device;
    friend class ProgramCache;
    /**
     * @param vs Specifes the vertex shader source.
     * @param fs Specifes the fragment shader source.
     */
    Program(const std::string& vs, const std::string& fs);
    virtual ~Program();

    /**
     * Set engin built-in program type.
     * @param type Specifies the program type.
     */
    void setProgramType(ProgramType type);
    void recordCreate();
    void restoreAfterContextLoss() override;
    std::string describe() const override;
    /// Waits for the reflection data if it has not arrived yet.
    void resolve() const
    {
        if (!_resolved)
            waitForReflection();
    }
    void waitForReflection() const;

    std::string _vertexShader; ///< Vertex shader.
    std::string _fragmentShader; ///< Fragment shader.
    ProgramType _programType = ProgramType::CUSTOM_PROGRAM; ///< built-in program type, initial value is CUSTOM_PROGRAM.

    ProgramHandle _handle;
    std::shared_ptr<const ProgramSource> _source;
    std::shared_ptr<ProgramReflection> _reflection;
    uint64_t _createdInPacket = 0;
    const void* _sharedUniforms = nullptr; ///< What the last draw passed, in the packet with serial _sharedPacket.
    uint64_t _sharedPacket = 0;
    uint32_t _sharedContentId = 0;
    std::shared_ptr<VertexLayout> _spriteLayout;

    mutable bool _resolved = false;
    mutable bool _valid = false;
    mutable std::unordered_map<std::string, UniformInfo> _uniformInfos[2]; ///< Indexed by stage.
    mutable std::unordered_map<int, UniformInfo> _uniformsByLocation[2];
    mutable std::unordered_map<std::string, AttributeBindInfo> _attributes;
    mutable UniformLocation _builtinUniformLocation[UNIFORM_MAX];
    mutable int _builtinAttributeLocation[ATTRIBUTE_MAX];
    mutable int _maxLocation[2] = {-1, -1};
};

//end of _backend group
/// @}
CC_BACKEND_END
