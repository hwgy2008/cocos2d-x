#pragma once

#include "Shader.h"

namespace ccshader {

/** The versions of the shading language that are written by changing declarations only. */
enum class GlslVersion
{
    GLSL_330, ///< Desktop OpenGL.
    ESSL_100, ///< All OpenGL ES devices.
    ESSL_300, ///< OpenGL ES devices, for shaders that need newer features.
    GLSL_450, ///< Input for SPIR-V that is translated further.
    /**
     * Input for SPIR-V that Vulkan uses. What differs from OpenGL is made up for here:
     * - Depth is converted to 0 to 1 unless the constant 1 says no. A point is one pixel big if the shader does not say.
     * - Images of the window are upside down, so gl_FragCoord, gl_PointCoord and dFdy() are corrected with the push
     *   constant "cc_Flip". See dependsOnFlip().
     * - Uniforms are in set 0, textures in set 1.
     */
    GLSL_450_VULKAN,
    GLSL_450_VULKAN_MOBILE ///< The same, but keeps the precisions, which only mobile devices use.
};

struct GeneratedText
{
    std::string text;
    std::vector<int> lines; ///< The line of the source every generated line comes from, 0 if there is none.
};

/** Function bodies stay as they are, so the result calculates exactly what the source does. */
GeneratedText emitGlsl(const ParsedProgram& program, Stage stage, GlslVersion version);

/** Whether the fragment shader uses something whose direction depends on what it draws to. */
bool dependsOnFlip(const ParsedProgram& program);

/**
 * The name the vertex shader uses for a uniform. OpenGL ES 2.0 requires the same precision in both stages, but
 * their defaults differ, so the vertex shader gets a name of its own then.
 */
std::string vertexUniformName(const ParsedProgram& program, const Declaration& uniform, GlslVersion version);

}
