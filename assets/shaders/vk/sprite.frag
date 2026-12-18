#version 450

// 精灵批处理的片段着色器（Vulkan 版）。
// 与 assets/shaders/gl/sprite.frag 逐行对应，只改了绑定方式：
//   u_Texture 固定为 set 0 / binding 0 的 combined image sampler，
//   每张纹理各自持有一个描述符集，由 VKRenderer2D 按批次切换。

layout(location = 0) in vec2 v_UV;
layout(location = 1) in vec4 v_Color;

layout(set = 0, binding = 0) uniform sampler2D u_Texture;

layout(location = 0) out vec4 FragColor;

void main() {
    vec4 color = texture(u_Texture, v_UV) * v_Color;

    // 与 GL 版相同的阈值：只丢弃"完全透明"的像素（alpha 为 0，即 0/255）。
    if (color.a < (1.0 / 255.0)) {
        discard;
    }

    FragColor = color;
}
