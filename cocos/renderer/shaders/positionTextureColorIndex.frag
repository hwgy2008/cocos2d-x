/*
 * cocos2d for iPhone: http://www.cocos2d-iphone.org
 *
 * Copyright (c) 2011 Ricardo Quesada
 * Copyright (c) 2012 Zynga Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

const char* positionTextureColorIndex_frag = R"(
#ifdef GL_ES
precision lowp float;
#define MEDIUM mediump
#else
#define MEDIUM
#endif
varying MEDIUM float v_textureIndex; // see MergedVertex in CCTrianglesBatcher.cpp

varying vec4 v_fragmentColor;
varying vec2 v_texCoord;

uniform sampler2D u_texture0;
uniform sampler2D u_texture1;
uniform sampler2D u_texture2;
uniform sampler2D u_texture3;
uniform sampler2D u_texture4;
uniform sampler2D u_texture5;
uniform sampler2D u_texture6;
uniform sampler2D u_texture7;

void main()
{
    // The index is the same all over a triangle, so neighbouring pixels always take the same branch.
    vec4 color;
    MEDIUM float index = v_textureIndex;
    bool premultiplies = index > 31.5;
    if (premultiplies)
        index -= 32.0;
    MEDIUM float content = floor((index + 0.5) / 8.0);
    index -= content * 8.0;
    if (index < 0.5)
        color = texture2D(u_texture0, v_texCoord);
    else if (index < 1.5)
        color = texture2D(u_texture1, v_texCoord);
    else if (index < 2.5)
        color = texture2D(u_texture2, v_texCoord);
    else if (index < 3.5)
        color = texture2D(u_texture3, v_texCoord);
    else if (index < 4.5)
        color = texture2D(u_texture4, v_texCoord);
    else if (index < 5.5)
        color = texture2D(u_texture5, v_texCoord);
    else if (index < 6.5)
        color = texture2D(u_texture6, v_texCoord);
    else
        color = texture2D(u_texture7, v_texCoord);

    // Glyphs only say where to draw. See TrianglesCommand::TextureContent and labelOutline_frag.
    if (content > 0.5)
        color = vec4(1.0, 1.0, 1.0, content < 1.5 ? color.a : content < 2.5 ? color.r * (1.0 - color.a) : color.r);
    color *= v_fragmentColor;
    if (premultiplies)
        color.rgb *= color.a;
    gl_FragColor = color;
}
)";
