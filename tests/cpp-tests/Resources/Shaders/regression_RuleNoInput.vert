uniform vec4 u_position;
void main()
{
    gl_Position = u_position;
    gl_PointSize = 40.0;
}
