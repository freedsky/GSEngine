#version 450

// 阴影调试视图（Vulkan，M15.3.2）：普通（非 compare）采样器读取级联深度图并显示为灰度。
layout(location = 0) in vec2 v_UV;
layout(location = 1) in float v_Layer;

layout(set = 0, binding = 0) uniform sampler2DArray u_ShadowCascade;

layout(location = 0) out vec4 FragColor;

void main() {
    float depth = clamp(texture(u_ShadowCascade, vec3(v_UV, v_Layer)).r, 0.0, 1.0);
    FragColor = vec4(vec3(depth), 1.0);
}
