#version 330 core

// 深度预通道顶点着色器（OpenGL，M15.3.2）：只输出裁剪空间位置，片段阶段不写颜色。
layout(location = 0) in vec3 a_Position;

uniform mat4 u_ViewProjection;
uniform mat4 u_Model;

void main() {
    gl_Position = u_ViewProjection * u_Model * vec4(a_Position, 1.0);
}
