#version 450

// 3D 网格顶点着色器（Vulkan 版）。
// 与 assets/shaders/gl/mesh.vert 逐行对应，只改 uniform 的传递方式：
//   u_ViewProjection / u_Model / u_Tint 走 push constant（共 144 字节，
//   对应 VKShader 的 Mesh 布局：0..64、64..128、128..144）。
// 注意：Camera3D 仍按 GL 约定输出矩阵；Y 翻转与 z [0,1] 修正由 VKRenderer3D
//       在写入 push constant 前左乘到 u_ViewProjection 上（见 §27.5.4）。

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_UV;

layout(push_constant) uniform MeshPush {
    mat4 u_ViewProjection;
    mat4 u_Model;
    vec4 u_Tint;
} pc;

layout(location = 0) out vec3 v_Normal;
layout(location = 1) out vec2 v_UV;

void main() {
    vec4 world = pc.u_Model * vec4(a_Position, 1.0);
    gl_Position = pc.u_ViewProjection * world;
    v_Normal = mat3(pc.u_Model) * a_Normal;
    v_UV = a_UV;
}
