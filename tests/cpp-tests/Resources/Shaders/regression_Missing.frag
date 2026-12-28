// @vertex regression_Missing.vert
// Nobody sets a_missing and u_missing.
#ifdef GL_ES
precision mediump float;
#endif
uniform sampler2D u_texture;
uniform sampler2D u_missing;
varying vec2 v_texCoord;
varying vec4 v_missing;
// v_missing.rgb is 0, but no compiler knows that, so none of them leaves out u_texture.
void main() { gl_FragColor = texture2D(u_missing, v_texCoord) * v_missing.a + vec4(v_missing.rgb, 0.0) * texture2D(u_texture, v_texCoord); }
