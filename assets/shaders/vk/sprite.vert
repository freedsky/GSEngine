#version 450

// 精灵批处理的顶点着色器（Vulkan 版）。
// 与 assets/shaders/gl/sprite.vert 逐行对应，只改了两处：
//   1. u_ViewProjection 走 push constant（64 字节，对应 VKShader 的管线布局）；
//   2. 顶点属性显式 location，由 VKRenderer2D 的顶点输入状态按 location 绑定。
// 注意：Y 轴翻转不在这里做，而在 VKRenderer2D 写入 push constant 之前对投影矩阵左乘
//       diag(1,-1,1,1)（见 log/添加Vulkan图形库支持.md §8.6）。

layout(location = 0) in vec2 a_Position;
layout(location = 1) in vec2 a_UV;
layout(location = 2) in vec4 a_Color;   // R8G8B8A8_UNORM，硬件自动归一化到 0..1

layout(push_constant) uniform SpritePush {
    mat4 u_ViewProjection;
} pc;

layout(location = 0) out vec2 v_UV;
layout(location = 1) out vec4 v_Color;

void main() {
    gl_Position = pc.u_ViewProjection * vec4(a_Position, 0.0, 1.0);
    v_UV = a_UV;
    v_Color = a_Color;
}
