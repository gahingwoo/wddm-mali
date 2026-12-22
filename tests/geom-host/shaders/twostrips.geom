#version 450
layout(points) in;
layout(triangle_strip, max_vertices = 8) out;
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
   for (int s = 0; s < 2; s++) {
      vec4 p = gl_in[0].gl_Position + vec4(0.21, 0.0, 0.0, 0.0) * float(s);
      vert(p + vec4(-0.1, -0.1, 0, 0), v_col[0], id);
      vert(p + vec4( 0.1, -0.1, 0, 0), v_col[0].gbra, id + 1u);
      vert(p + vec4(-0.1,  0.1, 0, 0), v_col[0].brga, id + 2u);
      vert(p + vec4( 0.1,  0.1, 0, 0), v_col[0], id + 3u);
      EndPrimitive();
   }
}
