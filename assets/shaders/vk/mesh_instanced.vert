#version 450

// 3D 实例化网格顶点着色器（Vulkan 版，M11 / M15.2）。
// 与 assets/shaders/gl/mesh_instanced.vert 逐行对应：
//   - 顶点属性 0/1/2 来自 Mesh；实例属性 3..6 = model 四列，7 = tint
//     （instance buffer 走 binding 1，VK_VERTEX_INPUT_RATE_INSTANCE）；
//   - push constant：u_ViewProjection + 选光下标 2×vec4（96 字节，顶点 + 片段阶段），
//     VK 修正矩阵由 VKRenderer3D 左乘到 u_ViewProjection 后再写入。

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_UV;
layout(location = 3) in vec4 a_Model0;
layout(location = 4) in vec4 a_Model1;
layout(location = 5) in vec4 a_Model2;
layout(location = 6) in vec4 a_Model3;
layout(location = 7) in vec4 a_Tint;

layout(push_constant) uniform InstancedPush {
    mat4 u_ViewProjection;
    vec4 u_LightSel0;
    vec4 u_LightSel1;
} pc;

layout(location = 0) out vec3 v_Normal;
layout(location = 1) out vec2 v_UV;
layout(location = 2) out vec3 v_WorldPos;
layout(location = 3) out vec4 v_Tint;

void main() {
    mat4 model = mat4(a_Model0, a_Model1, a_Model2, a_Model3);
    vec4 world = model * vec4(a_Position, 1.0);
    gl_Position = pc.u_ViewProjection * world;
    v_Normal = mat3(model) * a_Normal;
    v_UV = a_UV;
    v_WorldPos = world.xyz;
    v_Tint = a_Tint;
}
