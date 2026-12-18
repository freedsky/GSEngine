#version 450

// 3D 网格片段着色器（Vulkan 版）。
// 与 assets/shaders/gl/mesh.frag 逐行对应，只改绑定方式：
//   u_Texture 固定为 set 0 / binding 0 的 combined image sampler；
//   u_Tint 走 push constant（偏移 128，16 字节，与顶点阶段声明完全一致）。

layout(location = 0) in vec3 v_Normal;
layout(location = 1) in vec2 v_UV;

layout(push_constant) uniform MeshPush {
    mat4 u_ViewProjection;
    mat4 u_Model;
    vec4 u_Tint;
} pc;

layout(set = 0, binding = 0) uniform sampler2D u_Texture;

layout(location = 0) out vec4 FragColor;

void main() {
    vec4 base = texture(u_Texture, v_UV) * pc.u_Tint;
    vec3 normal = normalize(v_Normal);
    const vec3 lightDir = normalize(vec3(0.45, 0.8, 0.35));   // 指向光源的方向（世界空间）
    float ndl = max(dot(normal, lightDir), 0.0);
    float light = 0.28 + 0.72 * ndl;                          // 环境光 + 漫反射
    FragColor = vec4(base.rgb * light, base.a);
}
