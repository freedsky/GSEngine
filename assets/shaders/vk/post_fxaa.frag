#version 450

// 简化 FXAA（Vulkan，M15.5）：luma 边缘检测 + 沿边缘方向搜索混合。
layout(location = 0) in vec2 v_Uv;

layout(set = 0, binding = 0) uniform sampler2D u_TexA;

layout(push_constant) uniform PostPush {
    vec4 p0; // xy = texelSize, z = threshold, w = softKnee
    vec4 p1; // x = intensity, y = exposure, z = 保留, w = edgeThreshold
    vec4 p2; // xyz = lift, w = vignetteIntensity
    vec4 p3; // xyz = gamma, w = vignetteSoftness
    vec4 p4; // xyz = gain, w = 保留
} pc;

layout(location = 0) out vec4 FragColor;

float Luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

void main() {
    vec2 texel = pc.p0.xy;
    vec3 rgbM = texture(u_TexA, v_Uv).rgb;
    float lumaM = Luma(rgbM);
    vec3 rgbNW = texture(u_TexA, v_Uv + vec2(-1.0, -1.0) * texel).rgb;
    vec3 rgbNE = texture(u_TexA, v_Uv + vec2(1.0, -1.0) * texel).rgb;
    vec3 rgbSW = texture(u_TexA, v_Uv + vec2(-1.0, 1.0) * texel).rgb;
    vec3 rgbSE = texture(u_TexA, v_Uv + vec2(1.0, 1.0) * texel).rgb;
    float lumaNW = Luma(rgbNW);
    float lumaNE = Luma(rgbNE);
    float lumaSW = Luma(rgbSW);
    float lumaSE = Luma(rgbSE);
    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    if ((lumaMax - lumaMin) <= max(pc.p1.w, 1e-4)) {
        FragColor = vec4(rgbM, 1.0);
        return;
    }
    vec2 dir;
    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
    dir.y = ((lumaNW + lumaSW) - (lumaNE + lumaSE));
    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 * 0.125), 1.0 / 128.0);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, vec2(-8.0), vec2(8.0)) * texel;
    vec3 rgbA = 0.5 * (texture(u_TexA, v_Uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                       texture(u_TexA, v_Uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 rgbB = rgbA * 0.5 + 0.25 * (texture(u_TexA, v_Uv + dir * -0.5).rgb +
                                     texture(u_TexA, v_Uv + dir * 0.5).rgb);
    float lumaB = Luma(rgbB);
    FragColor = ((lumaB < lumaMin) || (lumaB > lumaMax)) ? vec4(rgbA, 1.0) : vec4(rgbB, 1.0);
}
