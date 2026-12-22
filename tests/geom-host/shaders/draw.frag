#version 450
layout(location = 0) in vec4 g_col;
layout(location = 1) flat in uint g_id;
layout(location = 0) out vec4 color;
void main() { color = vec4(g_col.rgb, float(g_id) + 1.0); }
