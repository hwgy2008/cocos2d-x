// @vertex regression_Point.vert
// Shows the coordinates of the rasterizer, whose direction depends on what is drawn to.
#ifdef GL_ES
precision highp float;
#endif
uniform float u_middle;
#ifdef METAL
uniform float u_targetHeight;
#endif
void main()
{
    float y = gl_FragCoord.y;
#ifdef METAL
    // Metal window coordinates start at the top, as do offscreen attachments.
    y = u_targetHeight - y;
#endif
    gl_FragColor = vec4(gl_PointCoord, step(u_middle, y), 1.0);
}
