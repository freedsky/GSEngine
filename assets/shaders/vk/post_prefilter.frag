#version 450

// Bloom 亮部预滤波 + 2x 降采样（Vulkan，M15.5）：软阈值提取亮部写入 1/2 分辨率目标。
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

vec3 Bright(vec2 uv) {
    vec3 c = texture(u_TexA, uv).rgb;
    float br = max(c.r, max(c.g, c.b));
    float threshold = pc.p0.z;
    float knee = max(threshold * pc.p0.w, 1e-4);
    float soft = clamp(br - threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee);
    float contrib = max(soft, br - threshold) / max(br, 1e-4);
    return c * contrib;
}

void main() {
    vec2 o = pc.p0.xy * 0.5;
    vec3 c = Bright(v_Uv + vec2(-o.x, -o.y)) + Bright(v_Uv + vec2(o.x, -o.y)) +
             Bright(v_Uv + vec2(-o.x, o.y)) + Bright(v_Uv + vec2(o.x, o.y));
    FragColor = vec4(c * 0.25, 1.0);
}
