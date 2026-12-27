#version 450

// 色彩分级（Vulkan，M15.5）：lift / gamma / gain（ASC-CDL 口径）+ 径向暗角。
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
    vec3 c = texture(u_TexA, v_Uv).rgb;
    c = max(c * pc.p4.xyz + pc.p2.xyz, vec3(0.0));
    c = pow(c, vec3(1.0) / max(pc.p3.xyz, vec3(1e-3)));
    float d = length(v_Uv - vec2(0.5)) * 1.41421356;
    float span = max(pc.p3.w, 1e-3);
    float vig = 1.0 - pc.p2.w * smoothstep(1.0 - span, 1.0, d);
    FragColor = vec4(c * vig, 1.0);
}
