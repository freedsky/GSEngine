#version 330 core

// Bloom 降采样（OpenGL，M15.5）：4 点盒式滤波，目标分辨率是源的一半。
in vec2 v_Uv;

uniform sampler2D u_TexA;
uniform vec2 u_TexelSize; // 1 / srcSize

out vec4 FragColor;

void main() {
    vec2 o = u_TexelSize * 0.5;
    vec3 c = texture(u_TexA, v_Uv + vec2(-o.x, -o.y)).rgb +
             texture(u_TexA, v_Uv + vec2(o.x, -o.y)).rgb +
             texture(u_TexA, v_Uv + vec2(-o.x, o.y)).rgb +
             texture(u_TexA, v_Uv + vec2(o.x, o.y)).rgb;
    FragColor = vec4(c * 0.25, 1.0);
}
