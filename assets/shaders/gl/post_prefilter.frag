#version 330 core

// Bloom 亮部预滤波 + 2x 降采样（OpenGL，M15.5）：软阈值提取亮部写入 1/2 分辨率目标。
in vec2 v_Uv;

uniform sampler2D u_TexA;   // 场景 HDR
uniform vec2 u_TexelSize;   // 1 / srcSize
uniform float u_Threshold;  // 亮部阈值
uniform float u_Knee;       // 软阈值比例 [0,1]

out vec4 FragColor;

vec3 Bright(vec2 uv) {
    vec3 c = texture(u_TexA, uv).rgb;
    float br = max(c.r, max(c.g, c.b));
    float knee = max(u_Threshold * u_Knee, 1e-4);
    float soft = clamp(br - u_Threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee);
    float contrib = max(soft, br - u_Threshold) / max(br, 1e-4);
    return c * contrib;
}

void main() {
    vec2 o = u_TexelSize * 0.5;
    vec3 c = Bright(v_Uv + vec2(-o.x, -o.y)) + Bright(v_Uv + vec2(o.x, -o.y)) +
             Bright(v_Uv + vec2(-o.x, o.y)) + Bright(v_Uv + vec2(o.x, o.y));
    FragColor = vec4(c * 0.25, 1.0);
}
