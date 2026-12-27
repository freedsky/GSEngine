#version 450

// 链末尾直通（Vulkan，M15.5）：把最终 LDR 纹理写入调用方当前渲染通道的颜色附件。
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
    FragColor = vec4(texture(u_TexA, v_Uv).rgb, 1.0);
}
