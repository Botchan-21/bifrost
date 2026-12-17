#version 450
/*
 * SSA Taint-Analysis Verification Fragment Shader for Bifröst v1.0.0.
 * Verifies that UV atlas coordinate math (`v_uv * 2.0 + 0.125`) is preserved at 32-bit highp
 * while downstream fragment color math (`texel * tint + bias`) receives FP16 RelaxedPrecision.
 */
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() {
    vec2 atlas_uv = v_uv * 2.0 + vec2(0.125);
    vec4 texel = texture(u_tex, atlas_uv);
    o_color = texel * vec4(0.95, 0.98, 1.0, 1.0) + vec4(0.01);
}
