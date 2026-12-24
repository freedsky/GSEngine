#version 330 core
// 3D UI 片段着色器（OpenGL）：无光照，贴图 × tint（保留 alpha，配合 alpha 混合）。
in vec2 v_UV;

uniform sampler2D u_Texture;
uniform vec4 u_Tint;

out vec4 FragColor;

void main() {
    FragColor = texture(u_Texture, v_UV) * u_Tint;
}
