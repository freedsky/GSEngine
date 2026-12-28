#version 330 core

// 3D 网格顶点着色器（OpenGL 版，M15.1）。
// 与 assets/shaders/vk/mesh.vert 逐行对应，只改 uniform 的传递方式：
//   OpenGL：u_ViewProjection / u_Model 是普通 uniform；光照走 LightingBlock UBO（binding 1）；
//   Vulkan：两者走 push constant（见 vk/mesh.vert 与 VKShader 的 Mesh 布局）。
// 相机矩阵按 GL 约定（NDC y 向上、z ∈ [-1, 1]）由 Camera3D 给出；
// Vulkan 的 y 翻转 / z 映射修正集中在 VKRenderer3D，不在这里做。

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_UV;
layout(location = 3) in vec4 a_Weights;

uniform mat4 u_ViewProjection;
uniform mat4 u_Model;

out vec3 v_Normal;
out vec2 v_UV;
out vec3 v_WorldPos;
out vec4 v_Weights;

void main() {
    vec4 world = u_Model * vec4(a_Position, 1.0);
    gl_Position = u_ViewProjection * world;
    // MVP 约定：模型矩阵只做旋转 / 平移 / 等比缩放，mat3(u_Model) 足以变换法线，
    // 着色器里再归一化。非等比缩放时法线会有偏差（后续需要再换成逆转置矩阵）。
    v_Normal = mat3(u_Model) * a_Normal;
    v_UV = a_UV;
    v_WorldPos = world.xyz;
    v_Weights = a_Weights;
}
