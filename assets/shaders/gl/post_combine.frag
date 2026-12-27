#version 330 core

// Bloom 合成（OpenGL，M15.5）：场景 HDR + bloom * intensity。
in vec2 v_Uv;

uniform sampler2D u_TexA;  // 场景 HDR（或链上一步结果）
uniform sampler2D u_TexB;  // bloom 最顶层升采样结果
uniform float u_Intensity;

out vec4 FragColor;

void main() {
    vec3 scene = texture(u_TexA, v_Uv).rgb;
    vec3 bloom = texture(u_TexB, v_Uv).rgb;
    FragColor = vec4(scene + bloom * u_Intensity, 1.0);
}
