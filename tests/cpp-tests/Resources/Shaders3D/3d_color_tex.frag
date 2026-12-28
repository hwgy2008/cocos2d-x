// @vertex 3d_position_tex.vert | 3d_position_skin_tex.vert
#ifdef GL_ES
varying mediump vec2 TextureCoordOut;
#else
varying vec2 TextureCoordOut;
#endif
uniform vec4 u_color;
uniform sampler2D u_sampler0;

void main(void)
{
    gl_FragColor = texture2D(u_sampler0, TextureCoordOut) * u_color;
}

