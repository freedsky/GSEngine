#version 450

// ACES 近似曲线色调映射 + 曝光（Vulkan，M15.5）：HDR 线性 → LDR [0,1]。
layout(location = 0) in vec2 v_Uv;

layout(set = 0, binding = 0) uniform sampler2D u_TexA;

layout(push_constant) uniform PostPush {
    vec4 p0; // xy = texelSize, z = threshold, w = softKnee
    vec4 p1; // x = intensity, y = exposure, z = 保留, w = edgeThreshold
    vec4 p2; // xyz = lift, w = vignetteIntensity
    vec4 p3; // xyz = gamma, w = vignetteSoftness
    vec4 p4; // xyz = gain, w = 保留
} pc;

layout(location = 0) out vec4 FragColor;

void main() {
    vec3 x = max(texture(u_TexA, v_Uv).rgb * pc.p1.y, vec3(0.0));
    vec3 mapped = clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
    FragColor = vec4(mapped, 1.0);
}
