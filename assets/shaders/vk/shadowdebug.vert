#version 450

// 阴影调试视图（Vulkan，M15.3.2）：四象限显示 4 层级联深度图。
// 无顶点缓冲，gl_VertexID 生成三角带四边形；u_Quad / u_Layer 走 push constant（32 字节）。
layout(push_constant) uniform DebugPush {
    vec4 u_Quad;    // x0, y0, width, height（NDC）
    float u_Layer;
    float pad[3];
} pc;

layout(location = 0) out vec2 v_UV;
layout(location = 1) out float v_Layer;

void main() {
    vec2 corner = vec2((gl_VertexIndex & 1) != 0 ? 1.0 : 0.0,
                       (gl_VertexIndex & 2) != 0 ? 1.0 : 0.0);
    v_UV = corner;
    v_Layer = pc.u_Layer;
    gl_Position = vec4(pc.u_Quad.x + corner.x * pc.u_Quad.z, pc.u_Quad.y + corner.y * pc.u_Quad.w,
                       0.0, 1.0);
}
