#version 330 core

// 链末尾直通（OpenGL，M15.5）：把最终 LDR 纹理写回调用方当前绑定的渲染目标。
in vec2 v_Uv;

uniform sampler2D u_TexA;

out vec4 FragColor;

void main() {
    FragColor = vec4(texture(u_TexA, v_Uv).rgb, 1.0);
}
