// @vertex regression_Rule.vert
// Red comes from the first texture, green from the cube.
#ifdef GL_ES
precision mediump float;
#endif
uniform sampler2D u_texture;
uniform samplerCube u_cube;
uniform vec4 u_color;
varying vec2 v_texCoord;
void main() { gl_FragColor = vec4(texture2D(u_texture, v_texCoord).r, textureCube(u_cube, vec3(1.0, 0.0, 0.0)).g, 0.0, 1.0) * u_color; }
