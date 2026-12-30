// @vertex positionColor_vert
// Asks for highp, but uses a name that is reserved in GLSL ES 3.00.
#ifdef GL_ES
precision highp float;
#endif
uniform vec4 u_tint;
void main()
{
    vec4 sample = u_tint;
    gl_FragColor = sample;
}
