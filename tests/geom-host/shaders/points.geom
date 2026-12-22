#version 450
layout(triangles) in;
layout(points, max_vertices = 3) out;
layout(location = 0) in vec4 v_col[];
layout(location = 1) flat in uint v_id[];
layout(location = 0) out vec4 g_col;
layout(location = 1) flat out uint g_id;
void vert(vec4 p, vec4 c, uint id)
{
   gl_Position = p;
   gl_PointSize = 5.0;
   g_col = c;
   g_id = id;
   EmitVertex();
}
void main()
{
   uint id = 1000u * uint(gl_PrimitiveIDIn) + v_id[0];
   for (int i = 0; i < 3; i++)
      vert(gl_in[i].gl_Position, v_col[i], id + uint(i));
}
