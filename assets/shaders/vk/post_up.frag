#version 450

// Bloom 升采样合成（Vulkan，M15.5）：本层降采样结果 + 下一层累积的 4 点帐篷上采样。
layout(location = 0) in vec2 v_Uv;

layout(set = 0, binding = 0) uniform sampler2D u_TexA;
layout(set = 0, binding = 1) uniform sampler2D u_TexB;

layout(push_constant) uniform PostPush {
    vec4 p0; // xy = texelSize, z = threshold, w = softKnee
    vec4 p1; // x = intensity, y = exposure, z = 保留, w = edgeThreshold
    vec4 p2; // xyz = lift, w = vignetteIntensity
    vec4 p3; // xyz = gamma, w = vignetteSoftness
    vec4 p4; // xyz = gain, w = 保留
} pc;

layout(location = 0) out vec4 FragColor;

void main() {
    vec2 t = pc.p0.xy;
    vec3 up = texture(u_TexB, v_Uv + vec2(-t.x, -t.y)).rgb +
              texture(u_TexB, v_Uv + vec2(t.x, -t.y)).rgb +
              texture(u_TexB, v_Uv + vec2(-t.x, t.y)).rgb +
              texture(u_TexB, v_Uv + vec2(t.x, t.y)).rgb;
    up *= 0.25;
    FragColor = vec4(texture(u_TexA, v_Uv).rgb + up, 1.0);
}
