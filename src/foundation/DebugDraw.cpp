#include "foundation/DebugDraw.h"

#include <algorithm>
#include <cmath>

// glm::two_pi 在 gtc 扩展里，核心 glm.hpp 不含（同 glm::translate/rotate/scale）。
#include <glm/gtc/constants.hpp>

#include "core/Log.h"
#include "foundation/TextRenderer.h"
#include "render/Renderer2D.h"
#include "render/Sprite.h"

namespace gs {
namespace {

// 线宽下限：小于半像素的线在 320×240 上会被 NEAREST 采样成"有时有一像素、
// 有时没有"的虚线，看起来像渲染 bug。宁可稍粗一点，也要连续。
constexpr float kMinThickness = 1.0f;

// 段数上限：再多也没有视觉收益，只是白烧顶点。
constexpr int kMaxCircleSegments = 64;

bool g_WarnedNoText = false;

} // namespace

void DebugDraw::Begin(IRenderer2D& renderer, TextRenderer* text) noexcept {
    m_Renderer = &renderer;
    m_Text = text;
    m_Submitted = 0;
}

void DebugDraw::End() noexcept {
    m_Renderer = nullptr;
    m_Text = nullptr;
}

void DebugDraw::DrawQuad(const glm::vec2& center, const glm::vec2& size,
                         const glm::vec4& color) {
    if (!(size.x > 0.0f) || !(size.y > 0.0f)) {
        return; // 退化四边形不提交（与 Renderer2D 的判据一致）
    }
    m_Renderer->DrawQuad(center, size, color, kLayer);
    ++m_Submitted;
}

void DebugDraw::DrawSegment(const glm::vec2& from, const glm::vec2& to,
                            const glm::vec4& color, float thickness) {
    const glm::vec2 delta = to - from;
    const float length = glm::length(delta);
    if (!(length > 0.0f)) {
        return; // 零长度：画不出来，也没有意义
    }

    // 关键：DrawQuad 没有旋转参数，所以线段必须走 DrawSprite。
    // 旋转角取 atan2(dy, dx)，让"沿 +x 的细长矩形"转到线段方向上——
    // 旋转矩阵同样以 y 向下为正，两者用同一套约定，所以不用取负。
    Sprite sprite;
    sprite.position = (from + to) * 0.5f; // 线段中点 = 四边形中心
    sprite.size = {length, std::max(thickness, kMinThickness)};
    sprite.rotation = glm::atan(delta.y, delta.x);
    sprite.tint = color;
    sprite.layer = kLayer;

    m_Renderer->DrawSprite(sprite);
    ++m_Submitted;
}

void DebugDraw::Line(const glm::vec2& from, const glm::vec2& to, const glm::vec4& color,
                     float thickness) {
    if (!Ready()) {
        return;
    }
    DrawSegment(from, to, color, thickness);
}

void DebugDraw::Rect(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color,
                     float thickness) {
    if (!Ready() || !(size.x > 0.0f) || !(size.y > 0.0f)) {
        return;
    }

    const glm::vec2 half = size * 0.5f;
    const glm::vec2 topLeft{center.x - half.x, center.y - half.y};
    const glm::vec2 topRight{center.x + half.x, center.y - half.y};
    const glm::vec2 bottomRight{center.x + half.x, center.y + half.y};
    const glm::vec2 bottomLeft{center.x - half.x, center.y + half.y};

    // 四条边分别画，而不是画一个空心四边形——
    // 精灵管线只有实心四边形，做空心需要单独一套 UV/索引。
    DrawSegment(topLeft, topRight, color, thickness);
    DrawSegment(topRight, bottomRight, color, thickness);
    DrawSegment(bottomRight, bottomLeft, color, thickness);
    DrawSegment(bottomLeft, topLeft, color, thickness);
}

void DebugDraw::RectFilled(const glm::vec2& center, const glm::vec2& size,
                           const glm::vec4& color) {
    if (!Ready()) {
        return;
    }
    DrawQuad(center, size, color);
}

void DebugDraw::Circle(const glm::vec2& center, float radius, const glm::vec4& color,
                       int segments, float thickness) {
    if (!Ready() || !(radius > 0.0f)) {
        return;
    }

    // 半径小的时候少分段：4 像素的圆画 16 段，顶点全挤在几个像素里，
    // 接缝反而更毛躁；而大圆用 8 段会明显变成八边形。
    int count = (segments > 0) ? segments : ((radius <= 8.0f) ? 8 : 16);
    count = std::clamp(count, 3, kMaxCircleSegments);

    const float step = glm::two_pi<float>() / static_cast<float>(count);
    glm::vec2 previous{center.x + radius, center.y}; // 从 0 弧度开始

    // i 走到 count（含）：最后一段回到起点，闭合。
    for (int i = 1; i <= count; ++i) {
        const float angle = step * static_cast<float>(i);
        const glm::vec2 current{center.x + radius * std::cos(angle),
                                center.y + radius * std::sin(angle)};
        DrawSegment(previous, current, color, thickness);
        previous = current;
    }
}

void DebugDraw::Polygon(const glm::vec2* points, usize count, const glm::vec4& color,
                        bool closed, float thickness) {
    if (!Ready() || points == nullptr || count < 2) {
        return;
    }
    for (usize i = 0; i + 1 < count; ++i) {
        DrawSegment(points[i], points[i + 1], color, thickness);
    }
    if (closed && count > 2) {
        DrawSegment(points[count - 1], points[0], color, thickness);
    }
}

void DebugDraw::Cross(const glm::vec2& center, float size, const glm::vec4& color,
                      float thickness) {
    if (!Ready() || !(size > 0.0f)) {
        return;
    }
    DrawSegment({center.x - size, center.y}, {center.x + size, center.y}, color, thickness);
    DrawSegment({center.x, center.y - size}, {center.x, center.y + size}, color, thickness);
}

void DebugDraw::Text(const glm::vec2& position, std::string_view text, const glm::vec4& color,
                     float scale) {
    if (!Ready()) {
        return;
    }
    if (m_Text == nullptr || !m_Text->IsReady()) {
        // 没绑字体时的唯一用途就是画文字——不静默吞掉，否则"为什么这句不显示"
        // 要靠读源码才能查出来。只告警一次（调试绘制常在每帧路径上）。
        if (!g_WarnedNoText) {
            g_WarnedNoText = true;
            GS_LOG_WARN("DebugDraw: 未绑定 TextRenderer，Text() 调用被忽略");
        }
        return;
    }

    TextStyle style;
    style.color = color;
    style.scale = scale;
    style.layer = kTextLayer; // 压在形状之上，否则被自己画的框糊住

    m_Text->Draw(*m_Renderer, text, position, style);
    ++m_Submitted;
}

} // namespace gs
