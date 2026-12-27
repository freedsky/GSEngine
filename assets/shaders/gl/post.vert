#version 330 core

// 后处理全屏三角（OpenGL，M15.5）：不绑定顶点缓冲，gl_VertexID 生成覆盖整屏的大三角形。
// v_Uv 在屏幕内插值为 [0,1]：NDC(-1,-1) ↔ uv(0,0)（与 GL 纹理 v=0 在底部一致）。
out vec2 v_Uv;

void main() {
    vec2 pos = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_Uv = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
