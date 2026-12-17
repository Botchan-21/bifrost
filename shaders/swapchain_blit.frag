#version 450
/*
 * Fullscreen Valhall Fragment Shader for Mali Swapchain RenderPass presentation.
 * Keeps `v_uv` at full FP32 highp to avoid texel snapping on 2400x1080 displays.
 */
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() {
    o_color = textureLod(u_tex, v_uv, 0.0);
}
