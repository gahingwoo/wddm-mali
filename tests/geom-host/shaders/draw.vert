#version 450
layout(location = 0) in vec4 pos;
layout(location = 1) in vec4 col;
layout(location = 0) out vec4 v_col;
layout(location = 1) flat out uint v_id;
void main()
{
   gl_Position = vec4(pos.xy + vec2(0.17, -0.11) * float(gl_InstanceIndex), pos.z, 1.0);
   v_col = col;
   v_id = uint(gl_VertexIndex) + 100u * uint(gl_InstanceIndex);
}
