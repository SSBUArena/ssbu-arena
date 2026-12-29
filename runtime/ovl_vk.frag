#version 450
// see ovl_vk.vert
layout(location = 0) flat in vec4 v_col;
layout(location = 0) out vec4 o_col;
void main() { o_col = v_col; }
