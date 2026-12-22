#pragma once

// ---- 调试绘制（M5.2）--------------------------------------------------------
//
// 用途：把"看不见的东西"画出来——碰撞盒、实体局部坐标轴、瓦片网格、
// AI 巡逻点、传送门触发区。只在开发期用，不影响游戏逻辑。
//
// 用法（在 BeginScene / EndScene 之间，跟游戏内容同一批）：
//
//     m_DebugDraw.Begin(*m_Renderer, &m_Text);
//     for (const auto& entity : scene) {
//         m_DebugDraw.Rect(entity.transform.WorldPosition(), entity.size, kGreen);
//         m_DebugDraw.Cross(entity.transform.WorldPosition(), 3.0f, kRed);
//     }
//     m_DebugDraw.End();
//
// 为什么全部映射到 DrawQuad：
//   引擎只有一条精灵管线（M2 的合批依赖"所有东西都是四边形"）。
//   为画线单独做一个 line shader 会多一条管线、多一次状态切换、
//   还打断合批——一条 1 像素的线用"旋转的细长四边形"完全够用。
//
// 三条约定：
//   1. **必须在 Begin/End 之间调用**，否则空操作（不报错——调试绘制本来就
//      散落在各处，缺一个 Begin 就崩溃反而更烦）；
//   2. **layer 固定 250**：压在游戏内容之上、低于 SceneManager 的过渡黑幕(255)。
//      计划文档写的 32000 不成立——排序键里的 layer 只有 8 位（Sprite.layer 是 u8）；
//   3. **SetEnabled(false) 时全部空操作**，Release 里关掉只剩一次分支判断。

#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs {

class IRenderer2D;
class TextRenderer;

class DebugDraw {
public:
    static constexpr u8 kLayer = 250; // 形状
    static constexpr u8 kTextLayer = 252; // 文字压在形状之上

    void SetEnabled(bool value) noexcept { m_Enabled = value; }
    [[nodiscard]] bool IsEnabled() const noexcept { return m_Enabled; }

    // 每帧一次。text 可以为空——那样 Text() 什么都不画（只告警一次）。
    void Begin(IRenderer2D& renderer, TextRenderer* text = nullptr) noexcept;

    // 结束本帧的调试绘制。之后到下一次 Begin 之间的调用都是空操作。
    void End() noexcept;

    // ---- 图元 ----

    // 线段。thickness 是像素（世界单位），1.0 在 320×240 上就是 1 像素细线。
    void Line(const glm::vec2& from, const glm::vec2& to, const glm::vec4& color,
              float thickness = 1.0f);

    // 矩形**边框**（碰撞盒的标准画法）。center 是中心点，与 Sprite 约定一致。
    void Rect(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color,
              float thickness = 1.0f);

    // 实心矩形（区域高亮、扇形范围底）。
    void RectFilled(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color);

    // 圆（折线近似）。segments <= 0 时按半径自动选：半径 ≤ 8 用 8 段，否则 16 段。
    // 小圆给 16 段是浪费——4 像素的圆折线接缝根本看不出来。
    void Circle(const glm::vec2& center, float radius, const glm::vec4& color,
                int segments = 0, float thickness = 1.0f);

    // 折线（多边形边框）。points 为顶点表，closed=true 时首尾相连。
    void Polygon(const glm::vec2* points, usize count, const glm::vec4& color,
                 bool closed = true, float thickness = 1.0f);

    // 十字（实体原点标记）。size 是**半长**：Cross(p, 3) 覆盖 6×6。
    void Cross(const glm::vec2& center, float size, const glm::vec4& color,
               float thickness = 1.0f);

    // 调试文字。position 是左上角（与 TextRenderer 一致），不是中心。
    void Text(const glm::vec2& position, std::string_view text, const glm::vec4& color,
              float scale = 1.0f);

    // 本帧提交的图元数。给控制台 `stats` 与测试用。
    [[nodiscard]] u32 SubmittedShapes() const noexcept { return m_Submitted; }

private:
    [[nodiscard]] bool Ready() const noexcept { return m_Enabled && m_Renderer != nullptr; }

    void DrawSegment(const glm::vec2& from, const glm::vec2& to, const glm::vec4& color,
                     float thickness);
    void DrawQuad(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color);

    IRenderer2D* m_Renderer = nullptr;
    TextRenderer* m_Text = nullptr;
    bool m_Enabled = true;
    u32 m_Submitted = 0;
};

} // namespace gs
