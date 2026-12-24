#version 450
// 3D UI 顶点着色器（Vulkan 版，E6.7）：push_constant 布局
// { u_ViewProjection, u_Model, u_Tint, u_UvRect }（160B，对应 VKShader 的 UI 布局）。
// u_UvRect 允许采样图集子区（3D 文本逐字形用）；默认 (0,0,1,1)。仅位置 + UV，无光照。
layout(location = 0) in vec3 a_Position;
layout(location = 2) in vec2 a_UV;

layout(push_constant) uniform UiPush {
    mat4 u_ViewProjection;
    mat4 u_Model;
    vec4 u_Tint;
    vec4 u_UvRect;
} pc;

layout(location = 1) out vec2 v_UV;

void main() {
    gl_Position = pc.u_ViewProjection * pc.u_Model * vec4(a_Position, 1.0);
    v_UV = pc.u_UvRect.xy + a_UV * pc.u_UvRect.zw;
}
