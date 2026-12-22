#version 450
layout(lines_adjacency) in;
layout(triangle_strip, max_vertices = 4) out;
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
   vert(gl_in[0].gl_Position, v_col[0], id);
   vert(gl_in[1].gl_Position, v_col[1], id);
   vert(gl_in[2].gl_Position, v_col[2], id);
   vert(gl_in[3].gl_Position, v_col[3], id);
}
