#version 330 core

// 精灵批处理的顶点着色器。
// 顶点已经在世界坐标里（SpriteBatch 已经把位置、旋转、翻转都算好了），
// 所以这里只做一次投影，没有 model 矩阵——这也是批处理省下开销的地方。

layout(location = 0) in vec2 a_Position;
layout(location = 1) in vec2 a_UV;
layout(location = 2) in vec4 a_Color;   // 属性是 u8vec4 归一化，OpenGL 自动转成 0..1

uniform mat4 u_ViewProjection;

out vec2 v_UV;
out vec4 v_Color;

void main() {
    gl_Position = u_ViewProjection * vec4(a_Position, 0.0, 1.0);
    v_UV = a_UV;
    v_Color = a_Color;
}
