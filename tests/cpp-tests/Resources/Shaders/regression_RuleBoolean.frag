// @vertex regression_Rule.vert
#ifdef GL_ES
precision mediump float;
#endif
uniform bool u_first;
uniform bvec3 u_rest;
varying vec2 v_texCoord;
void main() { gl_FragColor = vec4(u_first ? 1.0 : 0.0, u_rest.x ? 1.0 : 0.0, u_rest.y ? 1.0 : 0.0, u_rest.z ? 1.0 : 0.0); }
