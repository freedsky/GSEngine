#version 450
// 3D UI 片段着色器（Vulkan 版，E6.7）：无光照，texture × tint（保留 alpha）。
// 与 vk/ui.vert 同一 push_constant 布局（160B，UiPush）；纹理 set0/binding0。
layout(location = 1) in vec2 v_UV;

layout(push_constant) uniform UiPush {
    mat4 u_ViewProjection;
    mat4 u_Model;
    vec4 u_Tint;
    vec4 u_UvRect;
} pc;

layout(set = 0, binding = 0) uniform sampler2D u_Texture;

layout(location = 0) out vec4 FragColor;

void main() {
    FragColor = texture(u_Texture, v_UV) * pc.u_Tint;
}
