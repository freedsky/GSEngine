#version 450

// 后处理全屏三角（Vulkan，M15.5）：无顶点缓冲，gl_VertexIndex 生成覆盖整屏的大三角形。
// Vulkan NDC(-1,-1) 对应图像左上角，v_Uv(0,0) 即源纹理左上角 → 全链保持正立朝向。
layout(location = 0) out vec2 v_Uv;

void main() {
    vec2 pos = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    v_Uv = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
