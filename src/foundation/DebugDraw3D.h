#pragma once

// ---- 调试绘制 3D（M9.4）-----------------------------------------------------
//
// 与 2D DebugDraw 同构：把碰撞体等"看不见的东西"画成线框。
// 3D 渲染器没有线段图元，因此线段用 PrimitiveMeshCache 的单位立方体缩放成细长条，
// 通过模型矩阵贴到中点/方向；与 2D "旋转细长四边形当线" 是同一哲学。
//
// 用法（Renderer3D BeginScene / EndScene 之间，与场景网格同批）：
//     m_DebugDraw3D.Begin(*m_Renderer3D);
//     m_DebugDraw3D.Box(center, size, rotation, color);
//     m_DebugDraw3D.End();
// 必须在 Begin/End 之间调用，否则空操作；SetEnabled(false) 时全部空操作。

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "core/Types.h"

namespace gs {

class IRenderer3D;
class Mesh;

class DebugDraw3D {
public:
    static constexpr float kDefaultThickness = 0.03f;

    void SetEnabled(bool value) noexcept { m_Enabled = value; }
    [[nodiscard]] bool IsEnabled() const noexcept { return m_Enabled; }
    // true：线框走无光照路径（自发光原色，M15.2 光源范围可视化用）；默认 false 保持旧行为。
    void SetUnlit(bool value) noexcept { m_Unlit = value; }
    [[nodiscard]] bool Unlit() const noexcept { return m_Unlit; }

    // 每帧一次（Renderer3D::BeginScene 之后）。
    void Begin(IRenderer3D& renderer) noexcept;
    void End() noexcept;

    // 线段：单位立方体缩成 (thickness, thickness, length) 细条，局部 +Z 对齐线段方向。
    void Line(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color,
              float thickness = kDefaultThickness);

    // 长方体线框（12 条棱）。
    void Box(const glm::vec3& center, const glm::vec3& size, const glm::quat& rotation,
             const glm::vec4& color, float thickness = kDefaultThickness);

    // 球体线框（XY / XZ / YZ 三个大圆折线近似）。
    void Sphere(const glm::vec3& center, float radius, const glm::vec4& color,
                int segments = 24, float thickness = kDefaultThickness);

    // 胶囊线框（轴向局部 Y）：上下两端圆环 + 四条侧母线。
    void Capsule(const glm::vec3& center, float radius, float height, const glm::quat& rotation,
                 const glm::vec4& color, int segments = 16, float thickness = kDefaultThickness);

    // 圆柱线框（轴向局部 Y）：上下圆环 + 四条侧母线。
    void Cylinder(const glm::vec3& center, float radius, float height, const glm::quat& rotation,
                  const glm::vec4& color, int segments = 16, float thickness = kDefaultThickness);

    // 无限平面示意线框：平面点 + 法线，画 halfSize 大小的网格与法线指示线。
    void Plane(const glm::vec3& point, const glm::vec3& normal, float halfSize,
               const glm::vec4& color, float thickness = kDefaultThickness);

    // 三角网格线框（顶点按 origin/rotation 变换后逐三角形描边）。
    void MeshWireframe(const glm::vec3& origin, const glm::quat& rotation,
                       const glm::vec3* vertices, u32 vertexCount, const u32* indices,
                       u32 indexCount, const glm::vec4& color,
                       float thickness = kDefaultThickness);

    // 本帧提交的线段条数。给测试用。
    [[nodiscard]] u32 SubmittedShapes() const noexcept { return m_Submitted; }

private:
    [[nodiscard]] bool Ready() const noexcept {
        return m_Enabled && m_Renderer != nullptr && m_Mesh != nullptr;
    }

    IRenderer3D* m_Renderer = nullptr;
    const Mesh* m_Mesh = nullptr;
    bool m_Enabled = true;
    bool m_Unlit = false;
    u32 m_Submitted = 0;
};

} // namespace gs
