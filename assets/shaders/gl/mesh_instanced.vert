#version 330 core

// 3D 实例化网格顶点着色器（OpenGL 版，M11 / M15.1）。
// 与 assets/shaders/vk/mesh_instanced.vert 逐行对应：
//   - 顶点属性 0/1/2 来自 Mesh（position/normal/uv），与 mesh.vert 一致；
//   - 实例属性 3..6 = model 矩阵的 4 列（GLM 列主序），7 = tint；由实例缓冲每实例步进一次
//     （glVertexAttribDivisor=1）；
//   - u_ViewProjection 仍是每帧常量（按批设置一次，而不是每物体设置）。

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_UV;
layout(location = 3) in vec4 a_Model0;
layout(location = 4) in vec4 a_Model1;
layout(location = 5) in vec4 a_Model2;
layout(location = 6) in vec4 a_Model3;
layout(location = 7) in vec4 a_Tint;

uniform mat4 u_ViewProjection;

out vec3 v_Normal;
out vec2 v_UV;
out vec3 v_WorldPos;
out vec4 v_Tint;

void main() {
    mat4 model = mat4(a_Model0, a_Model1, a_Model2, a_Model3);
    vec4 world = model * vec4(a_Position, 1.0);
    gl_Position = u_ViewProjection * world;
    // 与 mesh.vert 同口径：MVP 约定等比缩放，mat3(model) 足以变换法线。
    v_Normal = mat3(model) * a_Normal;
    v_UV = a_UV;
    v_WorldPos = world.xyz;
    v_Tint = a_Tint;
}
