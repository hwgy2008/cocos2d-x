// @vertex regression_Point.vert
// Shows the coordinates of the rasterizer, whose direction depends on what is drawn to.
#ifdef GL_ES
precision highp float;
#endif
uniform float u_middle;
void main() { gl_FragColor = vec4(gl_PointCoord, step(u_middle, gl_FragCoord.y), 1.0); }
