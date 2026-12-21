#pragma once

#include <algorithm>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs::gui {

// ---- UI 布局纯函数 ----------------------------------------------------------
// UI 空间约定与引擎一致：原点左上、x 向右、y 向下，单位是 UI 单位（参考分辨率下的像素）。
// 本文件不依赖场景/组件/渲染，只做锚点矩形换算，方便单测与复用。
//
// offset 的语义（按轴区分，一套四元向量同时覆盖「拉伸」与「定点尺寸」两种布局）：
//   - 轴向上 anchorMin == anchorMax（定点）：
//       offset[0] = 相对锚点的左/上偏移；offset[2] = 宽/高。
//       例：父矩形 1280x720，anchorMin=anchorMax=(0.5,0.5)，
//           offset=(-80,-24,160,48) → 中心在 (640,360) 的 160x48 按钮。
//   - 轴向上 anchorMin != anchorMax（拉伸）：
//       offset[0] = 距 anchorMin 边的内缩；offset[2] = 距 anchorMax 边的内缩。
//       例：anchorMin=(0,0), anchorMax=(1,1), offset=(0,0,0,0) → 铺满父矩形；
//           offset=(8,8,8,8) → 四边各留 8 的边距。
// 两轴可独立混用（横向拉伸 + 纵向定点是常见工具栏/标题条布局）。
//
// pivot 只作为组件字段保留（序列化 + 后续旋转/缩放/编辑器变换手柄的基准），
// 不参与当前轴对齐布局的矩形换算，避免与 offset 的语义重叠。

[[nodiscard]] inline glm::vec2 NormalizedAnchorMin(const glm::vec2& anchorMin,
                                                   const glm::vec2& anchorMax) {
    return glm::vec2{std::min(anchorMin.x, anchorMax.x), std::min(anchorMin.y, anchorMax.y)};
}

[[nodiscard]] inline glm::vec2 NormalizedAnchorMax(const glm::vec2& anchorMin,
                                                   const glm::vec2& anchorMax) {
    return glm::vec2{std::max(anchorMin.x, anchorMax.x), std::max(anchorMin.y, anchorMax.y)};
}

[[nodiscard]] inline Rect ResolveRect(const glm::vec2& anchorMin, const glm::vec2& anchorMax,
                                      const glm::vec4& offset, const Rect& parentRect) {
    const glm::vec2 amin = NormalizedAnchorMin(anchorMin, anchorMax);
    const glm::vec2 amax = NormalizedAnchorMax(anchorMin, anchorMax);

    float x = 0.0f;
    float width = 0.0f;
    if (amin.x != amax.x) {
        const float left = parentRect.x + amin.x * parentRect.width + offset.x;
        const float right = parentRect.x + amax.x * parentRect.width - offset.z;
        x = left;
        width = std::max(0.0f, right - left);
    } else {
        x = parentRect.x + amin.x * parentRect.width + offset.x;
        width = std::max(0.0f, offset.z);
    }

    float y = 0.0f;
    float height = 0.0f;
    if (amin.y != amax.y) {
        const float top = parentRect.y + amin.y * parentRect.height + offset.y;
        const float bottom = parentRect.y + amax.y * parentRect.height - offset.w;
        y = top;
        height = std::max(0.0f, bottom - top);
    } else {
        y = parentRect.y + amin.y * parentRect.height + offset.y;
        height = std::max(0.0f, offset.w);
    }

    return Rect{x, y, width, height};
}

// 两个轴对齐矩形的交集；无重叠时返回宽高为 0 的矩形（x/y 为相交边界）。
[[nodiscard]] inline Rect IntersectRects(const Rect& a, const Rect& b) {
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.Right(), b.Right());
    const float y1 = std::min(a.Bottom(), b.Bottom());
    if (x1 <= x0 || y1 <= y0) {
        return Rect{x0, y0, 0.0f, 0.0f};
    }
    return Rect{x0, y0, x1 - x0, y1 - y0};
}

// 便捷构造：定点锚使用的 offset（x/y = 相对锚点的左/上偏移，w/h = 尺寸）。
[[nodiscard]] inline glm::vec4 FixedOffset(float left, float top, float width, float height) {
    return glm::vec4{left, top, width, height};
}

// 便捷构造：拉伸锚使用的 offset（左/上/右/下内缩）。
[[nodiscard]] inline glm::vec4 StretchOffset(float left, float top, float right, float bottom) {
    return glm::vec4{left, top, right, bottom};
}

} // namespace gs::gui
