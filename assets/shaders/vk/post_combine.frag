#version 450

// Bloom 合成（Vulkan，M15.5）：场景 HDR + bloom * intensity。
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
    vec3 scene = texture(u_TexA, v_Uv).rgb;
    vec3 bloom = texture(u_TexB, v_Uv).rgb;
    FragColor = vec4(scene + bloom * pc.p1.x, 1.0);
}
