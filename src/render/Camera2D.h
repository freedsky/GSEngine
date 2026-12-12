#pragma once

#include <glm/glm.hpp>

#include "core/Types.h"

namespace eva {

// 2D 正交相机。
//
// 坐标约定（与 docs/CONVENTIONS.md 一致）：
//   - 原点左上，x 向右，y 向下；
//   - position 表示"视口中心"对应的世界坐标，不是左上角；
//   - viewport 用逻辑像素，与 IWindow::Size() 同单位，DPI 缩放在平台层处理。
//
// 屏幕坐标 ⇄ 世界坐标的换算是纯仿射（平移 + 等比缩放，无旋转），
// 所以两个方向都能用同一组公式直接算，不经过矩阵求逆——
// 这样 ScreenToWorld 与 GetViewProjection 天然互逆，M2.7 的单测才有意义。
class Camera2D {
public:
    // 默认视口与引擎默认窗口一致；上层应在窗口尺寸变化时调用 SetViewport。
    Camera2D() = default;

    // ---- 属性 ----
    void SetPosition(const glm::vec2& position) noexcept { m_Position = position; }
    [[nodiscard]] const glm::vec2& Position() const noexcept { return m_Position; }

    // 缩放：1.0 = 一个世界单位占一个屏幕像素。
    // 值越大看得越"近"（可视范围变小）。<= 0 由实现钳制并记警告，
    // 否则 GetViewProjection 会得到 halfW = inf，画面直接消失。
    void SetZoom(float zoom) noexcept;
    [[nodiscard]] float Zoom() const noexcept { return m_Zoom; }

    void SetViewport(Extent2D viewport) noexcept { m_Viewport = viewport; }
    [[nodiscard]] Extent2D Viewport() const noexcept { return m_Viewport; }

    // ---- 矩阵 ----
    // 视图投影合成矩阵（无独立 View 矩阵：2D 下两者相乘就是一次正交映射，
    // 拆开只会让调用方多传一个 uniform 却没有任何收益）。
    // 可视范围 = [position - half/zoom, position + half/zoom]。
    [[nodiscard]] glm::mat4 GetViewProjection() const;

    // ---- 坐标换算 ----
    // screenPos：窗口内的像素坐标（左上原点，y 向下）。
    // 与 GetViewProjection 严格互逆：WorldToScreen(ScreenToWorld(p)) == p。
    [[nodiscard]] glm::vec2 ScreenToWorld(const glm::vec2& screenPos) const;
    [[nodiscard]] glm::vec2 WorldToScreen(const glm::vec2& worldPos) const;

private:
    glm::vec2 m_Position{0.0f, 0.0f};
    float m_Zoom = 1.0f;
    Extent2D m_Viewport{1280, 720};
};

} // namespace eva
