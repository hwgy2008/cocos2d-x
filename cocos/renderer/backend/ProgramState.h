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

#include <vector>
#include <string>
#include <unordered_map>
#include <cstdint>
#include <functional>
#include <memory>
#include "SmallVector.h"
#include "platform/CCPlatformMacros.h"
#include "base/CCRef.h"
#include "renderer/backend/Types.h"
#include "renderer/backend/Program.h"
#include "renderer/backend/VertexLayout.h"

NS_CC_BEGIN
class Renderer;
NS_CC_END

CC_BACKEND_BEGIN

class TextureBackend;
class VertexLayout;
struct TextureBinding;

/**
 * @addtogroup _backend
 * @{
 */

 /**
  * Store texture information.
  */
struct TextureInfo
{
    TextureInfo(const std::vector<uint32_t>& _slots, const std::vector<backend::TextureBackend*> _textures);
    TextureInfo() = default;
    TextureInfo(const TextureInfo &);
    ~TextureInfo();
    TextureInfo& operator=(TextureInfo&& rhs);
    TextureInfo& operator=(const TextureInfo& rhs);

    void retainTextures();
    void releaseTextures();

    std::vector<uint32_t> slot;
    std::vector<backend::TextureBackend*> textures;
};

/**
 * A program state object can create or reuse a program.
 * Each program state object keep its own unifroms and textures data.
 */
class CC_DLL ProgramState : public Ref
{
public:
    using UniformCallback = std::function<void(ProgramState*, const UniformLocation &)>;

    /**
     * @param program Specifies the program.
     */
    ProgramState(Program* program);
    
    ///destructor
    virtual ~ProgramState();
    
    /**
     * Deep clone ProgramState
     */
    ProgramState *clone() const;
    
    /**
     * Get the program object.
     */
    backend::Program* getProgram() const { return _program; }
    
    /**
     * Specify the value of a uniform variable for the current program state object.
     * @param uniformLocation Specifies the uniform location.
     * @param data Specifies the new values to be used for the specified uniform variable.
     * @param size Specifies the uniform data size.
     */
    void setUniform(const backend::UniformLocation& uniformLocation, const void* data, std::size_t size);

    /**
     * Get uniform location in given uniform name.
     * @param uniform Specifies the uniform name.
     * @return Uniform location.
     * @see `backend::UniformLocation getUniformLocation(backend::Uniform name) const`
     */
    backend::UniformLocation getUniformLocation(const std::string& uniform) const;

    /**
     * Get uniform location in a more efficient way by the given built-in uniform name.
     * @param uniform Specifies the engin built-in uniform name.
     * @return Uniform location.
     * @see `backend::UniformLocation getUniformLocation(backend::Uniform name) const`
     */
    backend::UniformLocation getUniformLocation(backend::Uniform name) const;

    /**
     * Get an attribute location by the actual attribute name.
     * @param name Specifies the attribute name.
     * @return Attribute location.
     * @see `int getAttributeLocation(const std::string& name) const`
     */
    inline int getAttributeLocation(const std::string& name) const { return _program->getAttributeLocation(name); }

    /**
     * Get an attribute location by the engine built-in attribute name.
     * @param name Specifies the built-in attribute name.
     * @return Attribute location.
     * @see `int getAttributeLocation(const std::string& name) const`
     */
    inline int getAttributeLocation(Attribute name) const { return _program->getAttributeLocation(name); }

    /**
     * A callback to update unifrom.
     * @param uniformLocation Specifies the uniform location.
     * @param unifromCallback Specifies a callback function to update the uniform.
     */
    void setCallbackUniform(const backend::UniformLocation&, const UniformCallback &);

    /**
     * Set texture.
     * @param uniformLocation Specifies texture location.
     * @param slot Specifies texture slot selector.
     * @param texture Specifies a pointer to backend texture.
     */
    void setTexture(const backend::UniformLocation& uniformLocation, uint32_t slot, backend::TextureBackend* texture);

    /**
     * Set textures in array.
     * @param uniformLocation Specifies texture location.
     * @param slots Specifies texture slot selector.
     * @param textures Specifies a vector of backend texture object.
     */
    void setTextureArray(const backend::UniformLocation& uniformLocation, const std::vector<uint32_t>& slots, const std::vector<backend::TextureBackend*> textures);

    /**
     * Get vertex texture informations
     * @return Vertex texture informations. Key is the texture location, Value store the texture informations
     */
    inline const std::unordered_map<int, TextureInfo>& getVertexTextureInfos() const { return getTextureInfos(ShaderStage::VERTEX); }

    /**
     * Get fragment texture informations
     * @return Fragment texture informations. Key is the texture location, Value store the texture informations
     */
    inline const std::unordered_map<int, TextureInfo>& getFragmentTextureInfos() const { return getTextureInfos(ShaderStage::FRAGMENT); }

    /**
     * Get the uniform callback function.
     * @return Uniform callback funciton.
     */
    const std::unordered_map<UniformLocation, UniformCallback, UniformLocation>& getCallbackUniforms() const;

    /**
     * Get vertex uniform buffer. The buffer store all the vertex uniform's data.
     * @param[out] buffer Specifies the pointer points to a vertex uniform storage.
     * @param[out] size Specifies the size of the buffer in bytes.
     */
    void getVertexUniformBuffer(char** buffer, std::size_t& size) const;

    /**
     * Get fragment uniform buffer. The buffer store all the fragment uniform's data for metal.
     * @param[out] buffer Specifies the pointer points to a fragment uniform storage.
     * @param[out] size Specifies the size of the buffer in bytes.
     */
    void getFragmentUniformBuffer(char** buffer, std::size_t& size) const;
    
    /**
    * An abstract base class that can be extended to support custom material auto bindings.
    *
    * Implementing a custom auto binding resolver allows the set of built-in parameter auto
    * bindings to be extended or overridden. Any parameter auto binding that is set on a
    * material will be forwarded to any custom auto binding resolvers, in the order in which
    * they are registered. If a registered resolver returns true (specifying that it handles
    * the specified autoBinding), no further code will be executed for that autoBinding.
    * This allows auto binding resolvers to not only implement new/custom binding strings,
    * but it also lets them override existing/built-in ones. For this reason, you should
    * ensure that you ONLY return true if you explicitly handle a custom auto binding; return
    * false otherwise.
    *
    * Note that the custom resolver is called only once for a GLProgramState object when its
    * node binding is initially set. This occurs when a material is initially bound to a
    * Node. The resolver is NOT called each frame or each time the GLProgramState is bound.
    *
    * If no registered resolvers explicitly handle an auto binding, the binding will attempt
    * to be resolved using the internal/built-in resolver, which is able to handle any
    * auto bindings found in the GLProgramState::AutoBinding enumeration.
    *
    * When an instance of a class that extends AutoBindingResolver is created, it is automatically
    * registered as a custom auto binding handler. Likewise, it is automatically unregistered
    * on destruction.
    *
    * @script{ignore}
    */
    class CC_DLL AutoBindingResolver {
    public:
        AutoBindingResolver();
        virtual ~AutoBindingResolver();
        /**
        * Called when an unrecognized uniform variable is encountered
        * during material loading.
        *
        * Implementations of this method should do a string comparison on the passed
        * in name parameter and decide whether or not they should handle the
        * parameter. If the parameter is not handled, false should be returned so
        * that other auto binding resolvers get a chance to handle the parameter.
        * Otherwise, the parameter should be set or bound and true should be returned.
        *
        * @param programState The ProgramState
        * @param uniformName Name of the uniform
        * @param autoBinding Name of the auto binding to be resolved.
        *
        * @return True if the auto binding is handled and the associated parameter is
        *      bound, false otherwise.
        */
        virtual bool resolveAutoBinding(ProgramState *, const std::string &uniformName, const std::string &autoBinding) = 0;
    };
    /**
    * Sets a uniform auto-binding.
    *
    * This method parses the passed in autoBinding string and attempts to convert it
    * to an enumeration value. If it matches to one of the predefined strings, it will create a
    * callback to get the correct value at runtime.
    *
    * @param uniformName The name of the material parameter to store an auto-binding for.
    * @param autoBinding A string matching one of the built-in AutoBinding enum constants.
    */
    void setParameterAutoBinding(const std::string &uniformName, const std::string &autoBinding);

    /**
     * Same as setUniform() for values that many program states are given, like the projection matrix.
     * @param contentId A number other than 0 that stands for the values. Nothing is done if they were the last ones written.
     */
    void setSharedUniform(const backend::UniformLocation& uniformLocation, const void* data, std::size_t size, uint32_t contentId)
    {
        if (_contentId == contentId && _contentLocation == uniformLocation.location[0])
            return;
        setUniform(uniformLocation, data, size);
        _contentId = contentId;
        _contentLocation = uniformLocation.location[0];
        _contentSize = static_cast<uint32_t>(size);
    }

    /**
     * Tells whether draws can be merged that only differ in their texture: the program is given nothing but the values of
     * setSharedUniform() and one texture in slot 0.
     * @return The id of these values, 0 if draws with this program state cannot be merged.
     */
    uint32_t getMergeableContentId() const
    {
        const bool mergeable = _contentSize == _vertexUniformBufferSize && !_callbackUniforms && _textures.size() == 1 && _textures.begin()->texture && _textures.begin()->slot == 0;
        return mergeable ? _contentId : 0;
    }
    /** Whether draws with the other program state look the same: both have the same program, values and textures. */
    bool hasSameContent(const ProgramState& other) const;

    /// The texture to merge. Only call it if getMergeableContentId() is not 0.
    TextureBackend* getMergeableTexture() const { return _textures.begin()->texture; }

    /**
     * Get the vertex layout. It belongs to this program state alone and can be changed.
     */
    const std::shared_ptr<VertexLayout>& getVertexLayout() const;

    /**
     * Uses a layout together with other program states, which saves every one of them its own.
     * getVertexLayout() replaces it by a copy.
     */
    void shareVertexLayout(const std::shared_ptr<VertexLayout>& layout);

    /// The layout as it is, nullptr if none was set or asked for yet.
    const VertexLayout* readVertexLayout() const { return _vertexLayout.get(); }

    /// The uniform values and textures as one recorded command needs them. Owned by the packet they were recorded in.
    struct Snapshot
    {
        const void* vertexUniforms = nullptr;
        const void* fragmentUniforms = nullptr;
        const TextureBinding* textures = nullptr;
        uint32_t textureCount = 0;
        uint32_t vertexUniformBytes = 0;
        uint32_t fragmentUniformBytes = 0;
        bool valid = false; ///< False when memory was exhausted.
    };
    /**
     * Copies the current values into the packet being recorded. Drawing repeatedly without changes in between shares one copy.
     */
    const Snapshot& record();
protected:

    ProgramState();

    /**
     * Set the vertex uniform data.
     * @param location Specifies the uniform location.
     * @param data Specifies the new values to be used for the specified uniform variable.
     * @param size Specifies the uniform data size.
     */
    void setVertexUniform(int location, const void* data, std::size_t size, std::size_t offset);

    /**
     * Set the fargment uniform data.
     * @param location Specifies the uniform location.
     * @param data Specifies the new values to be used for the specified uniform variable.
     * @param size Specifies the uniform data size.
     */
    void setFragmentUniform(int location, const void* data, std::size_t size);

    /**
     * Set the textures of one location.
     * @param stage Specifies the shader stage the location belongs to.
     * @param location Specifies the location of the textures.
     * @param slots Specifies slot selectors of the textures.
     * @param textures Specifies the textures to set in given location.
     * @param count Specifies the number of textures, 1 unless the location is an array.
     */
    void setTexturesInStage(ShaderStage stage, int location, const uint32_t* slots, backend::TextureBackend* const* textures, std::size_t count);

    const std::unordered_map<int, TextureInfo>& getTextureInfos(ShaderStage stage) const;

    ///Initialize.
    bool init(Program* program);
    void allocateUniforms(std::size_t vertexSize, std::size_t fragmentSize);
    
    /**
     * float3 etc in Metal has both sizeof and alignment same as float4, convert it before fill into uniform buffer
     * @param uniformInfo Specifies the uniform information.
     * @param srcData Specifies the new values to be used for the specified uniform variable.
     * @param srcSize Specifies the uniform data size.
     * @param uniformBuffer Specifies the uniform buffer to update.
     */
    void convertAndCopyUniformData(const backend::UniformInfo& uniformInfo, const void* srcData, std::size_t srcSize, char* buffer, std::size_t bufferSize);
    void setUniformInStage(ShaderStage stage, int location, const void* data, std::size_t size);
    void write(char* buffer, std::size_t bufferSize, std::size_t offset, const void* data, std::size_t size);
    /**
    * Applies the specified custom auto-binding.
    *
    * @param uniformName Name of the shader uniform.
    * @param autoBinding Name of the auto binding.
    */
    void applyAutoBinding(const std::string &, const std::string &);

    backend::Program*                                       _program = nullptr;
    // Nearly every node owns a program state, so everything only few of them need is allocated on demand.
    using CallbackUniforms = std::unordered_map<UniformLocation, UniformCallback, UniformLocation>;
    std::unique_ptr<CallbackUniforms> _callbackUniforms;
    // Big enough for the built-in programs of sprites and labels.
    static constexpr std::size_t INLINE_UNIFORM_BYTES = 80;
    char _inlineUniforms[INLINE_UNIFORM_BYTES];
    char* _vertexUniformBuffer = nullptr; ///< Points to _inlineUniforms if they fit in there.
    char* _fragmentUniformBuffer = nullptr; ///< Points into the allocation of _vertexUniformBuffer.
    std::size_t _vertexUniformBufferSize = 0;
    std::size_t _fragmentUniformBufferSize = 0;
    bool _separateStages = false; ///< See Program::hasSeparateStages().
    uint32_t _contentId = 0; ///< Id of the last values written if they came from setSharedUniform(), otherwise 0.
    int _contentLocation = -1;
    uint32_t _contentSize = 0;

    struct BoundTexture
    {
        backend::TextureBackend* texture; ///< Retained, may be nullptr.
        int location;
        uint32_t slot;
        uint16_t element;
        uint16_t elementCount;
        ShaderStage stage;
    };
    SmallVector<BoundTexture, 2> _textures; ///< The second one is the alpha texture of ETC1.
    mutable std::unique_ptr<std::unordered_map<int, TextureInfo>> _textureInfos[2]; ///< Views of _textures by stage, made when they are asked for.

    std::unique_ptr<std::unordered_map<std::string, std::string>> _autoBindings;

    static std::vector<AutoBindingResolver*>                _customAutoBindingResolvers;
    mutable std::shared_ptr<VertexLayout> _vertexLayout;
    mutable bool _vertexLayoutShared = false;

    friend class cocos2d::Renderer;
    uint32_t _queueSerial = 0; ///< The filling of the render queues it was last kept for, see Renderer::keepUntilRendered().

    Snapshot _snapshot;
    uint64_t _snapshotPacket = 0; ///< Serial of the packet _snapshot belongs to, 0 when a value changed since.
};

//end of _backend group
/// @}
CC_BACKEND_END
