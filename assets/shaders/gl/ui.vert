#version 330 core
// 3D UI 顶点着色器（OpenGL）：仅位置 + UV，供 WorldSpace UI 四边形使用。
// u_UvRect 允许采样图集子区（3D 文本逐字形用）；默认 (0,0,1,1)。
layout(location = 0) in vec3 a_Position;
layout(location = 2) in vec2 a_UV;

uniform mat4 u_ViewProjection;
uniform mat4 u_Model;
uniform vec4 u_UvRect;

out vec2 v_UV;

void main() {
    gl_Position = u_ViewProjection * u_Model * vec4(a_Position, 1.0);
    v_UV = u_UvRect.xy + a_UV * u_UvRect.zw;
}
