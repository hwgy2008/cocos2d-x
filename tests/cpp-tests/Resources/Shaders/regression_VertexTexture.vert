attribute vec4 a_position;
attribute vec2 a_texCoord;
uniform mat4 u_MVPMatrix;
uniform sampler2D u_texture;
varying vec4 v_color;
void main()
{
    gl_Position = u_MVPMatrix * a_position;
    v_color = texture2D(u_texture, a_texCoord);
}
