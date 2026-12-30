#pragma once

#include "Preprocessor.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ccshader {

enum class Stage
{
    VERTEX,
    FRAGMENT
};

struct TypeInfo
{
    const char* name;
    uint32_t columns;
    uint32_t rows; ///< 0 for a sampler.
    bool isSampler() const { return rows == 0; }
};
/** Returns nullptr for a type that cannot be a uniform, attribute or varying. */
const TypeInfo* findType(std::string_view name);

/** A uniform, attribute or varying. */
struct Declaration
{
    const TypeInfo* type = nullptr;
    std::string name;       ///< What the game uses.
    std::string outputName; ///< What the generated text uses. Differs if the name is reserved in a newer language.
    std::string precision;  ///< Empty for the default.
    uint32_t arraySize = 0; ///< 0 if it is not an array.
    bool isInvariant = false;
    int line = 0;
};

struct ParsedStage
{
    Stage stage = Stage::VERTEX;
    std::string file;
    std::vector<Declaration> uniforms; ///< Samplers included.
    std::vector<Declaration> attributes;
    std::vector<Declaration> varyings;
    std::string floatPrecision, intPrecision; ///< Empty if the source does not say.
    bool checksForHighp = false; ///< Whether the source asks if fragment shaders have highp before it uses that.
    std::vector<std::string> extensions;
    Tokens body; ///< Everything but the declarations above.

    bool uses(const std::string& name) const;
};

struct UniformBlockMember
{
    Declaration declaration;
    uint32_t offset = 0; ///< In bytes, std140.
};

/** Both stages of a program and what they share. */
struct ParsedProgram
{
    ParsedStage vertex, fragment;
    std::vector<UniformBlockMember> uniforms; ///< One block for both stages.
    uint32_t uniformBytes = 0;
    std::vector<Declaration> samplers; ///< The index is the texture slot.
};

struct ShaderSource
{
    std::string file; ///< For messages.
    std::string text;
};

ParsedProgram parseProgram(const ShaderSource& vertex, const ShaderSource& fragment, const Macros& macros, Diagnostics& diagnostics);

/** Reports what OpenGL ES 2.0 devices may reject. */
void checkBaseLevel(const ParsedProgram& program, Diagnostics& diagnostics);

}
