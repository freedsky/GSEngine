#include "framework/ui/UIBar.h"

#include <algorithm>
#include <cmath>

#include "render/Renderer2D.h"
#include "render/Sprite.h"

namespace eva {
namespace {

// 凹槽的九宫格边距：图集里 bar_slot 就是 1px 边框。
constexpr float kSlotInset = 1.0f;

} // namespace

float UIBar::Ratio() const noexcept {
    // `!(x > 0)` 一并挡住 0、负数和 NaN —— 写成 `x <= 0` 的话 NaN 会溜过去，
    // 一路传到 round() 变成 NaN 宽度，最后是"整条血条凭空消失"。
    if (!(m_MaxValue > 0.0f)) {
        return 0.0f;
    }

    const float ratio = m_Value / m_MaxValue;
    if (!std::isfinite(ratio)) {
        return 0.0f;
    }
    return std::clamp(ratio, 0.0f, 1.0f);
}

void UIBar::OnDraw(UIDrawContext& ctx) {
    if (ctx.atlas == nullptr) {
        return;
    }

    const Rect bounds = WorldBounds();
    if (bounds.IsEmpty()) {
        return;
    }

    // 与 UIPanel 同一套像素对齐：血条位置静态，取整零代价；
    // 不对齐时 1px 边框会被 NEAREST 采样成忽粗忽细。
    const float x = std::round(bounds.x);
    const float y = std::round(bounds.y);
    const float w = std::round(bounds.width);
    const float h = std::round(bounds.height);

    if (w < 1.0f || h < 1.0f) {
        return;
    }

    // ---- 槽 ----
    // 比 2px 还窄时九宫格会互相挤成负尺寸，直接不画槽：
    // 这么小的条本来也看不出边框，画了只是噪声。
    if (m_SlotVisible && w > 2.0f * kSlotInset && h > 2.0f * kSlotInset) {
        const UiNineSlice slice = UiMakeNineSlice(kUiBarSlotRect, kSlotInset);

        const float midWidth = w - 2.0f * kSlotInset;
        const float midHeight = h - 2.0f * kSlotInset;
        const float right = x + w;
        const float bottom = y + h;

        const Rect uvs[9] = {
            slice.topLeft,    slice.top,    slice.topRight,
            slice.left,       slice.center, slice.right,
            slice.bottomLeft, slice.bottom, slice.bottomRight,
        };
        // 左上角 + 尺寸，与 UIPanel 同一种排布，方便两边对照。
        const float quads[9][4] = {
            {x, y, kSlotInset, kSlotInset},
            {x + kSlotInset, y, midWidth, kSlotInset},
            {right - kSlotInset, y, kSlotInset, kSlotInset},

            {x, y + kSlotInset, kSlotInset, midHeight},
            {x + kSlotInset, y + kSlotInset, midWidth, midHeight},
            {right - kSlotInset, y + kSlotInset, kSlotInset, midHeight},

            {x, bottom - kSlotInset, kSlotInset, kSlotInset},
            {x + kSlotInset, bottom - kSlotInset, midWidth, kSlotInset},
            {right - kSlotInset, bottom - kSlotInset, kSlotInset, kSlotInset},
        };

        const u16 orderBase = ctx.renderer.AllocateOrderRange(9);

        for (int i = 0; i < 9; ++i) {
            if (quads[i][2] <= 0.0f || quads[i][3] <= 0.0f) {
                continue;
            }

            Sprite sprite;
            sprite.texture = ctx.atlas;
            sprite.size = {quads[i][2], quads[i][3]};
            sprite.position = {quads[i][0] + quads[i][2] * 0.5f,
                               quads[i][1] + quads[i][3] * 0.5f};
            sprite.uv = uvs[i];
            sprite.tint = kUiColors.barSlotTint;
            sprite.layer = ctx.layer;
            sprite.order = static_cast<u16>(orderBase + static_cast<u16>(i));
            ctx.renderer.DrawSprite(sprite);
        }
    }

    // ---- 填充 ----
    const float innerWidth = w - 2.0f * m_Padding;
    const float innerHeight = h - 2.0f * m_Padding;
    if (innerWidth < 1.0f || innerHeight < 1.0f) {
        return;
    }

    const float ratio = Ratio();
    if (ratio <= 0.0f) {
        return; // 空条：不提交 0 宽的 quad
    }

    float filled = std::round(innerWidth * ratio);

    // 有血就必须看得见一丝。round 会把 0.4px 抹成 0，画面就成了
    // "条空了但人还活着"——这种画面比"一丝血"更容易被当成 bug。
    filled = std::clamp(filled, 1.0f, innerWidth);

    // 填充在槽之后提交，order 天然更大，不依赖 layer 或 sequence 的次级排序。
    Sprite sprite;
    sprite.texture = ctx.atlas;
    sprite.size = {filled, innerHeight};
    sprite.position = {x + m_Padding + filled * 0.5f, y + h * 0.5f};
    sprite.uv = UiToUv(kUiBarFillRect);
    sprite.tint = m_FillColor;
    sprite.layer = ctx.layer;
    sprite.order = ctx.renderer.AllocateOrderRange(1);
    ctx.renderer.DrawSprite(sprite);
}

} // namespace eva
