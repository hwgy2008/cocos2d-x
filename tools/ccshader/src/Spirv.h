#pragma once

#include "GlslEmitter.h"

#include <cstdint>
#include <vector>

namespace ccshader {

struct SpirvProgram
{
    std::vector<uint32_t> vertex, fragment;
};

/**
 * Compiles both stages with glslang, for one of the versions GLSL_450. Every platform does this, because it finds mistakes that would otherwise
 * show up on a device only. Also makes sure that the offsets of the uniforms are the ones we give to the game.
 */
bool compileSpirv(const ParsedProgram& program, GlslVersion version, SpirvProgram& result, Diagnostics& diagnostics);

/** Checks generated text with the rules of its own version, which can be stricter than those for SPIR-V. */
bool checkGlsl(const ParsedStage& stage, const GeneratedText& generated, GlslVersion version, Diagnostics& diagnostics);

/** Translates with SPIRV-Cross. The entry point is "main0", a texture has the index of its slot. */
bool translateToMetal(const ParsedProgram& program, const SpirvProgram& spirv, std::string& vertex, std::string& fragment, Diagnostics& diagnostics);

}
