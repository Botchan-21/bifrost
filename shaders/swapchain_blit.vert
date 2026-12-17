#version 450
/*
 * Fullscreen Triangle Vertex Shader (zero vertex buffer) for Mali Swapchain Blit-to-RenderPass fix.
 * Supports sub-rect UV scaling, cropping, and Y-flipped blits via `uv_scale_bias`.
 */
layout(push_constant) uniform BlitPC {
    vec4 uv_scale_bias; /* xy = uv_scale, zw = uv_bias */
} pc;

layout(location = 0) out vec2 v_uv;

void main() {
    vec2 raw_uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    v_uv = raw_uv * pc.uv_scale_bias.xy + pc.uv_scale_bias.zw;
    gl_Position = vec4(raw_uv * 2.0 - 1.0, 0.0, 1.0);
}
