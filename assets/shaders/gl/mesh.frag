#version 330 core

// 3D 网格片段着色器（OpenGL 版）。
// 与 assets/shaders/vk/mesh.frag 逐行对应，只改绑定方式：
//   OpenGL：u_Texture 普通采样器、u_Tint 普通 uniform；
//   Vulkan：采样器固定 set 0 / binding 0，u_Tint 走 push constant。
// 基础光照 = 环境光 + 单方向光 Lambert 漫反射；光源方向为世界空间常量，
// 两个后端逐位一致（不进 uniform / push constant，避免额外参数与差异）。

in vec3 v_Normal;
in vec2 v_UV;

uniform sampler2D u_Texture;
uniform vec4 u_Tint;

out vec4 FragColor;

void main() {
    vec4 base = texture(u_Texture, v_UV) * u_Tint;
    vec3 normal = normalize(v_Normal);
    const vec3 lightDir = normalize(vec3(0.45, 0.8, 0.35));   // 指向光源的方向（世界空间）
    float ndl = max(dot(normal, lightDir), 0.0);
    float light = 0.28 + 0.72 * ndl;                          // 环境光 + 漫反射
    FragColor = vec4(base.rgb * light, base.a);
}
