// @vertex positionColor_vert
// Shows a color as exactly as the output can hold it.
#ifdef GL_ES
precision highp float;
#endif
uniform vec4 u_tint;
void main() { gl_FragColor = u_tint; }
