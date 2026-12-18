#version 330 core

// 精灵批处理的片段着色器。
// 一个程序同时服务"贴图精灵"和"纯色矩形"：
// 纯色矩形绑定的是 1×1 白纹理，乘出来就是 tint 本身。

in vec2 v_UV;
in vec4 v_Color;

uniform sampler2D u_Texture;

out vec4 FragColor;

void main() {
    vec4 color = texture(u_Texture, v_UV) * v_Color;

    // 只丢弃"完全透明"的像素（alpha 为 0，即 0/255）。
    // 不用 0.001 之类的小阈值：8 位 alpha 的最小非零值是 1/255 ≈ 0.0039，
    // 阈值取大了会把几乎透明的边缘像素一并丢掉，反而出现锯齿。
    if (color.a < (1.0 / 255.0)) {
        discard;
    }

    FragColor = color;
}
