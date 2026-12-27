#version 330 core

// 阴影调试视图（OpenGL，M15.3.2）：把 4 层级联深度图按四象限铺在屏幕空间。
// 不绑定顶点缓冲：用 gl_VertexID 生成三角带单位四边形，u_Quad 给出 NDC 矩形。
uniform vec4 u_Quad;   // x0, y0, width, height（NDC）
uniform float u_Layer;

out vec2 v_UV;
out float v_Layer;

void main() {
    vec2 corner = vec2((gl_VertexID & 1) != 0 ? 1.0 : 0.0, (gl_VertexID & 2) != 0 ? 1.0 : 0.0);
    v_UV = corner;
    v_Layer = u_Layer;
    gl_Position = vec4(u_Quad.x + corner.x * u_Quad.z, u_Quad.y + corner.y * u_Quad.w, 0.0, 1.0);
}
