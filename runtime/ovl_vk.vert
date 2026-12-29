#version 450
// The overlay's rectangles (nvn_vk_draw.c ovl_flush): one instance each, corners in pixels and colour. Compiled into ovl_spv.h with glslang (see that file).
layout(location = 0) in vec4 a_rect;
layout(location = 1) in vec4 a_col;
layout(push_constant) uniform PC { vec2 scale; } pc;      // 2 / width, 2 / height of the picture
layout(location = 0) flat out vec4 v_col;
void main() {
    vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    v_col = a_col;
    gl_Position = vec4(mix(a_rect.xy, a_rect.zw, corner) * pc.scale - 1.0, 0.0, 1.0);
}
