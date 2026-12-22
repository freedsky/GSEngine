#version 330 core

// 3D 实例化网格片段着色器（OpenGL 版，M11）。
// 与 mesh.frag 的光照公式逐行一致；tint 来自逐实例的插值变量 v_Tint，
// 不透明阶段无混合、关闭背面剔除，全部与逐物体路径保持同一画面口径。

in vec3 v_Normal;
in vec2 v_UV;
in vec4 v_Tint;

uniform sampler2D u_Texture;

out vec4 FragColor;

void main() {
    vec4 base = texture(u_Texture, v_UV) * v_Tint;
    vec3 normal = normalize(v_Normal);
    const vec3 lightDir = normalize(vec3(0.45, 0.8, 0.35));   // 指向光源的方向（世界空间）
    float ndl = max(dot(normal, lightDir), 0.0);
    float light = 0.28 + 0.72 * ndl;                          // 环境光 + 漫反射
    FragColor = vec4(base.rgb * light, base.a);
}
