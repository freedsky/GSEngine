#version 450

// 3D 实例化网格片段着色器（Vulkan 版，M11）。
// 与 gl/mesh_instanced.frag 同一公式；采样器固定 set 0 / binding 0，
// tint 走顶点插值（不再使用 push constant）。

layout(location = 0) in vec3 v_Normal;
layout(location = 1) in vec2 v_UV;
layout(location = 2) in vec4 v_Tint;

layout(set = 0, binding = 0) uniform sampler2D u_Texture;

layout(location = 0) out vec4 FragColor;

void main() {
    vec4 base = texture(u_Texture, v_UV) * v_Tint;
    vec3 normal = normalize(v_Normal);
    const vec3 lightDir = normalize(vec3(0.45, 0.8, 0.35));   // 指向光源的方向（世界空间）
    float ndl = max(dot(normal, lightDir), 0.0);
    float light = 0.28 + 0.72 * ndl;                          // 环境光 + 漫反射
    FragColor = vec4(base.rgb * light, base.a);
}
