attribute vec4 a_position;
attribute vec2 a_texCoord;
attribute vec4 a_missing;
uniform mat4 u_MVPMatrix;
varying vec2 v_texCoord;
varying vec4 v_missing;
void main()
{
    gl_Position = u_MVPMatrix * a_position;
    v_texCoord = a_texCoord;
    v_missing = a_missing;
}
