#version 450
layout(triangles, invocations = 2) in;
layout(triangle_strip, max_vertices = 3) out;
layout(location = 0) in vec4 v_col[];
layout(location = 1) flat in uint v_id[];
layout(location = 0) out vec4 g_col;
layout(location = 1) flat out uint g_id;
void vert(vec4 p, vec4 c, uint id)
{
   gl_Position = p;
   g_col = c;
   g_id = id;
   EmitVertex();
}
void main()
{
   uint id = 1000u * uint(gl_PrimitiveIDIn) + v_id[0];
   vec4 d = vec4(0.05, 0.08, 0.0, 0.0) * float(gl_InvocationID);
   for (int i = 0; i < 3; i++)
      vert(gl_in[i].gl_Position + d, v_col[i], id + uint(gl_InvocationID));
}
