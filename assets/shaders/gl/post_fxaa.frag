#version 330 core

// 简化 FXAA（OpenGL，M15.5）：luma 边缘检测 + 沿边缘方向搜索混合。
in vec2 v_Uv;

uniform sampler2D u_TexA;
uniform vec2 u_TexelSize;      // 1 / screenSize
uniform float u_EdgeThreshold; // luma 对比低于该值直接输出原像素

out vec4 FragColor;

float Luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

void main() {
    vec3 rgbM = texture(u_TexA, v_Uv).rgb;
    float lumaM = Luma(rgbM);
    vec3 rgbNW = texture(u_TexA, v_Uv + vec2(-1.0, -1.0) * u_TexelSize).rgb;
    vec3 rgbNE = texture(u_TexA, v_Uv + vec2(1.0, -1.0) * u_TexelSize).rgb;
    vec3 rgbSW = texture(u_TexA, v_Uv + vec2(-1.0, 1.0) * u_TexelSize).rgb;
    vec3 rgbSE = texture(u_TexA, v_Uv + vec2(1.0, 1.0) * u_TexelSize).rgb;
    float lumaNW = Luma(rgbNW);
    float lumaNE = Luma(rgbNE);
    float lumaSW = Luma(rgbSW);
    float lumaSE = Luma(rgbSE);
    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    if ((lumaMax - lumaMin) <= max(u_EdgeThreshold, 1e-4)) {
        FragColor = vec4(rgbM, 1.0);
        return;
    }
    vec2 dir;
    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
    dir.y = ((lumaNW + lumaSW) - (lumaNE + lumaSE));
    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 * 0.125), 1.0 / 128.0);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, vec2(-8.0), vec2(8.0)) * u_TexelSize;
    vec3 rgbA = 0.5 * (texture(u_TexA, v_Uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                       texture(u_TexA, v_Uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 rgbB = rgbA * 0.5 + 0.25 * (texture(u_TexA, v_Uv + dir * -0.5).rgb +
                                     texture(u_TexA, v_Uv + dir * 0.5).rgb);
    float lumaB = Luma(rgbB);
    FragColor = ((lumaB < lumaMin) || (lumaB > lumaMax)) ? vec4(rgbA, 1.0) : vec4(rgbB, 1.0);
}
