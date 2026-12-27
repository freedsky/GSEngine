#version 450

// 深度预通道顶点着色器（Vulkan，M15.3.2）：与 gl/shadowdepth.vert 对应，
// u_ViewProjection / u_Model 走 push constant（128 字节）；矩阵已由渲染器左乘剪裁修正。
layout(location = 0) in vec3 a_Position;

layout(push_constant) uniform ShadowPush {
    mat4 u_ViewProjection;
    mat4 u_Model;
} pc;

void main() {
    gl_Position = pc.u_ViewProjection * pc.u_Model * vec4(a_Position, 1.0);
}
