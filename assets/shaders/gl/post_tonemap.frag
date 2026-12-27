#version 330 core

// ACES 近似曲线色调映射 + 曝光（OpenGL，M15.5）：HDR 线性 → LDR [0,1]。
// 与 PostProcess.h 的 AcesTonemap 逐表达式一致（单测对拍）。
in vec2 v_Uv;

uniform sampler2D u_TexA;
uniform float u_Exposure;

out vec4 FragColor;

void main() {
    vec3 x = max(texture(u_TexA, v_Uv).rgb * u_Exposure, vec3(0.0));
    vec3 mapped = clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
    FragColor = vec4(mapped, 1.0);
}
