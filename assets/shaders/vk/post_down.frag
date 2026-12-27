#version 450

// Bloom 降采样（Vulkan，M15.5）：4 点盒式滤波，目标分辨率是源的一半。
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
    vec2 o = pc.p0.xy * 0.5;
    vec3 c = texture(u_TexA, v_Uv + vec2(-o.x, -o.y)).rgb +
             texture(u_TexA, v_Uv + vec2(o.x, -o.y)).rgb +
             texture(u_TexA, v_Uv + vec2(-o.x, o.y)).rgb +
             texture(u_TexA, v_Uv + vec2(o.x, o.y)).rgb;
    FragColor = vec4(c * 0.25, 1.0);
}
