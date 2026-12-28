#version 450

// 3D 网格顶点着色器（Vulkan 版，M15.2）。
// 与 assets/shaders/gl/mesh.vert 逐行对应，只改 uniform 的传递方式：
//   u_ViewProjection / u_Model / u_Tint / u_ReceiveLight / u_AlphaCutoff / 选光下标走 push constant（192 字节）；
//   光照静态库走 set 1 / binding 0 的 LightingBlock UBO（4288 字节）。
// 注意：Camera3D 仍按 GL 约定输出矩阵；Y 翻转与 z [0,1] 修正由 VKRenderer3D
//       在写入 push constant 前左乘到 u_ViewProjection 上（见 §27.5.4）。

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_UV;
layout(location = 3) in vec4 a_Weights;

layout(push_constant) uniform MeshPush {
    mat4 u_ViewProjection;
    mat4 u_Model;
    vec4 u_Tint;
    float u_ReceiveLight;
    float u_AlphaCutoff;   // 片段阶段使用（M15.4）；顶点阶段只为与片段块偏移一致
    float u_Layered;       // M17.4：> 0.5 时按权重混合 4 层（片段阶段使用）
    float u_LayerPad0;
    vec4 u_LightSel0;   // 选中本地光下标 [0..3]
    vec4 u_LightSel1;   // 选中本地光下标 [4..6]，w = 选中数量
    vec4 u_LayerUvScale;   // M17.4：4 层 uvScale
} pc;

layout(location = 0) out vec3 v_Normal;
layout(location = 1) out vec2 v_UV;
layout(location = 2) out vec3 v_WorldPos;
layout(location = 3) out vec4 v_Weights;

void main() {
    vec4 world = pc.u_Model * vec4(a_Position, 1.0);
    gl_Position = pc.u_ViewProjection * world;
    v_Normal = mat3(pc.u_Model) * a_Normal;
    v_UV = a_UV;
    v_WorldPos = world.xyz;
    v_Weights = a_Weights;
}
