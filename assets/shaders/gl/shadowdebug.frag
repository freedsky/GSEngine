#version 330 core

// 阴影调试视图（OpenGL，M15.3.2）：普通（非 compare）采样器读取深度并显示为灰度。
// 采样期间 GL 侧会把级联纹理的 TEXTURE_COMPARE_MODE 临时切到 NONE，画完恢复。
in vec2 v_UV;
in float v_Layer;

uniform sampler2DArray u_ShadowCascade;

out vec4 FragColor;

void main() {
    float depth = clamp(texture(u_ShadowCascade, vec3(v_UV, v_Layer)).r, 0.0, 1.0);
    FragColor = vec4(vec3(depth), 1.0);
}
