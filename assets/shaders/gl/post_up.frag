#version 330 core

// Bloom 升采样合成（OpenGL，M15.5）：本层降采样结果 + 下一层累积的 4 点帐篷上采样。
in vec2 v_Uv;

uniform sampler2D u_TexA;   // 本层降采样（较大分辨率）
uniform sampler2D u_TexB;   // 下一层升采样累积（较小分辨率）
uniform vec2 u_TexelSize;   // 1 / size(A)（目标层分辨率）

out vec4 FragColor;

void main() {
    vec2 t = u_TexelSize;
    vec3 up = texture(u_TexB, v_Uv + vec2(-t.x, -t.y)).rgb +
              texture(u_TexB, v_Uv + vec2(t.x, -t.y)).rgb +
              texture(u_TexB, v_Uv + vec2(-t.x, t.y)).rgb +
              texture(u_TexB, v_Uv + vec2(t.x, t.y)).rgb;
    up *= 0.25;
    FragColor = vec4(texture(u_TexA, v_Uv).rgb + up, 1.0);
}
