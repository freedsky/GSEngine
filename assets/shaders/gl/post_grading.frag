#version 330 core

// 色彩分级（OpenGL，M15.5）：lift / gamma / gain（ASC-CDL 口径）+ 径向暗角。
in vec2 v_Uv;

uniform sampler2D u_TexA;
uniform vec3 u_Lift;
uniform vec3 u_Gamma;
uniform vec3 u_Gain;
uniform float u_VignetteIntensity;
uniform float u_VignetteSoftness;

out vec4 FragColor;

void main() {
    vec3 c = texture(u_TexA, v_Uv).rgb;
    c = max(c * u_Gain + u_Lift, vec3(0.0));
    c = pow(c, vec3(1.0) / max(u_Gamma, vec3(1e-3)));
    float d = length(v_Uv - vec2(0.5)) * 1.41421356; // 0 = 中心，1 = 角落
    float span = max(u_VignetteSoftness, 1e-3);
    float vig = 1.0 - u_VignetteIntensity * smoothstep(1.0 - span, 1.0, d);
    FragColor = vec4(c * vig, 1.0);
}
