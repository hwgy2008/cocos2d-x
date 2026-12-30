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

/**
 * The lines that set the precision of a fragment shader, "highp" or "mediump". Shaders of the engine use CC_FRAGMENT_PRECISION, see ccShaders.h
 * for it and for the reasons.
 *
 * Shared by the engine and tools/ccshader, which reads the shaders without compiling the C++ code around them. The game finds a program by its
 * text, so both need exactly the same. Change GENERATOR_VERSION in tools/ccshader/src/Builder.h with it, then no older ccshader is used.
 *
 * Desktop OpenGL does not know precisions, so they are only set if GL_ES is defined. Some devices with OpenGL ES 2.0 have no highp in fragment
 * shaders and do not define GL_FRAGMENT_PRECISION_HIGH. For them mediump is the best there is.
 */
#define CC_PRECISION_STATEMENT(PRECISION) \
    "#ifdef GL_ES\n" \
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n" \
    "precision " PRECISION " float;\n" \
    "#else\n" \
    "precision mediump float;\n" \
    "#endif\n" \
    "#endif\n"
