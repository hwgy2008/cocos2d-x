attribute vec4 a_position;
uniform mat4 u_MVPMatrix;
uniform float u_pointSize;
void main()
{
    gl_Position = u_MVPMatrix * a_position;
    gl_PointSize = u_pointSize;
}
