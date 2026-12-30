/****************************************************************************
Copyright (c) 2011      Zynga Inc.
Copyright (c) 2012 		cocos2d-x.org
Copyright (c) 2013-2016 Chukong Technologies Inc.
Copyright (c) 2017-2018 Xiamen Yaji Software Co., Ltd.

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

/// @cond DO_NOT_SHOW

#include "platform/CCPlatformMacros.h"
#include "renderer/backend/shader/ShaderPrecision.h"

/**
 * @addtogroup renderer
 * @{
 */

// Precision of the shaders below
//
// Every fragment shader of the engine starts with CC_FRAGMENT_PRECISION. That is highp, for two reasons:
//
// - The same picture has the same colors with every backend. lowp and mediump only say how exact a device has to be at least, the driver may be
//   more exact. Phones make use of that: with OpenGL ES a lowp shader can be calculated more exactly than with Vulkan. The colors differ then,
//   and the more often something is drawn over itself, the more they do. highp is 32 bits with every backend, so nobody who uses these shaders
//   has to know which backend draws.
// - It costs little. On a phone only what covers the whole screen many times became slower: outlined text and lit models that are drawn 10 to 12
//   times over each other by 7 to 15 %, images of 6 textures that are drawn 60 times over each other by 3 to 5 %.
//
// What it takes:
//
// - The color a shader puts out has to be highp as well, or it is rounded in the last step. A shader cannot say that, so the backends do it for every
//   shader that asks for highp: see toDriverSource() in GLExecutor.cpp and outputPrecision() in tools/ccshader. Devices with nothing newer than
//   OpenGL ES 2.0 cannot do it, there colors can still differ by one step.
// - Names that are reserved in GLSL ES 3.00, like "sample" and "texture", cannot be used. Such a shader would be rounded as on an old device.
// - Vertex shaders always have highp, and it is their default. That is why nothing is written there, not even for varyings.
// - Integers like u_effectType stay lowp. Every precision holds such small numbers exactly.
//
// Shaders of a game keep the precision they ask for. They need highp too if they have to look the same with every backend. In C++ they can start
// with CC_FRAGMENT_PRECISION as well.
//
// To use mediump instead, for example because a game covers the screen many times and its devices are too slow for that, build it with
//
//     PROP_SHADER_PRECISION=mediump      in gradle.properties of the Android app
//     -DCC_SHADER_PRECISION=mediump      for CMake
//
// - Both are the same option. It changes all shaders of the engine at once, for OpenGL ES and Vulkan. Desktop computers use highp in any case.
// - Colors then differ by 1 to 4 of 255 steps between OpenGL ES and Vulkan. Textures of more than 1024 pixels can look blocky when they are
//   enlarged, because 16 bits have only 1024 steps between 0.5 and 1.
// - layer_radialGradient and all vertex shaders stay highp. They calculate with pixels and positions, which needs more than 16 bits.
// - There is no lowp. It only has to hold numbers from -2 to 2, but positionTextureColorIndex gets numbers up to 63. Nothing would be gained with
//   Vulkan either, it makes the same of lowp and mediump.
// - Shader packages that are built by hand, for example for an update, need the same: see tools/ccshader/README.md.
//
// If only a few nodes are too slow, give them a shader of the game that says "precision mediump float;" instead, see Node::setProgramState().
// They are not batched then.
#ifndef CC_SHADER_PRECISION
#define CC_SHADER_PRECISION "highp"
#endif
#define CC_FRAGMENT_PRECISION CC_PRECISION_STATEMENT(CC_SHADER_PRECISION)

NS_CC_BEGIN

extern CC_DLL const char * positionColor_vert;
extern CC_DLL const char * positionColor_frag;
extern CC_DLL const char * positionTexture_vert;
extern CC_DLL const char * positionTexture_frag;
extern CC_DLL const char * positionTextureColor_vert;
extern CC_DLL const char * positionTextureColor_frag;
extern CC_DLL const char * positionTextureColorAlphaTest_frag;
extern CC_DLL const char * positionTextureColorIndex_vert;
extern CC_DLL const char * positionTextureColorIndex_frag;
extern CC_DLL const char * label_normal_frag;
extern CC_DLL const char * label_distanceNormal_frag;
extern CC_DLL const char * labelOutline_frag;
extern CC_DLL const char * labelDistanceFieldGlow_frag;
extern CC_DLL const char * lineColor3D_frag;
extern CC_DLL const char * lineColor3D_vert;
extern CC_DLL const char * positionColorLengthTexture_vert;
extern CC_DLL const char * positionColorLengthTexture_frag;
extern CC_DLL const char * positionColorTextureAsPointsize_vert;
extern CC_DLL const char * position_vert;
extern CC_DLL const char * position_frag;
extern CC_DLL const char * positionNoMVP_vert;
extern CC_DLL const char * layer_radialGradient_frag;
extern CC_DLL const char * grayScale_frag;
extern CC_DLL const char * positionTextureUColor_vert;
extern CC_DLL const char * positionTextureUColor_frag;
extern CC_DLL const char * positionUColor_vert;
extern CC_DLL const char * positionUColor_frag;
extern CC_DLL const char * etc1_frag;
extern CC_DLL const char * etc1Gray_frag;
extern CC_DLL const char * cameraClear_vert;
extern CC_DLL const char * cameraClear_frag;
extern CC_DLL const char* spineTwoColorTint_vert;
extern CC_DLL const char* spineTwoColorTint_frag;

extern CC_DLL const char * CC3D_color_frag;
extern CC_DLL const char * CC3D_colorNormal_frag;
extern CC_DLL const char * CC3D_colorNormalTexture_frag;
extern CC_DLL const char * CC3D_colorTexture_frag;
extern CC_DLL const char * CC3D_particleTexture_frag;
extern CC_DLL const char * CC3D_particleColor_frag;
extern CC_DLL const char * CC3D_particle_vert;
extern CC_DLL const char * CC3D_positionNormalTexture_vert;
extern CC_DLL const char * CC3D_skinPositionNormalTexture_vert;
extern CC_DLL const char * CC3D_positionTexture_vert;
extern CC_DLL const char * CC3D_skinPositionTexture_vert;
extern CC_DLL const char * CC3D_skybox_frag;
extern CC_DLL const char * CC3D_skybox_vert;
extern CC_DLL const char * CC3D_terrain_frag;
extern CC_DLL const char * CC3D_terrain_vert;
NS_CC_END
/**
 end of support group
 @}
 */
/// @endcond
