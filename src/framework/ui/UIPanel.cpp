#include "framework/ui/UIPanel.h"

#include <algorithm>
#include <cmath>

#include "render/Renderer2D.h"
#include "render/Sprite.h"

namespace eva {
namespace {

// 一块九宫格的几何：左上角 + 尺寸。
// 用左上角而不是中心来排布——九个块的位置关系一眼可读（右 = 左 + 宽），
// 只在提交给渲染器的那一刻才换算成"中心 + 尺寸"。
struct Quad {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

} // namespace

void UIPanel::OnDraw(UIDrawContext& ctx) {
    if (ctx.atlas == nullptr) {
        return;
    }

    const Rect bounds = WorldBounds();
    if (bounds.IsEmpty()) {
        return;
    }

    // 像素对齐：1px 的框线落在半个像素上时，NEAREST 会把它采样成 0 或 2 像素宽，
    // 表现是边框忽粗忽细、整块面板像在"呼吸"。UI 位置是静态的，取整零代价。
    // 宽度下限夹到 1：0 宽的面板不是"画不出来"，而是"不该被提交"。
    const float x = std::round(bounds.x);
    const float y = std::round(bounds.y);
    const float w = std::max(1.0f, std::round(bounds.width));
    const float h = std::max(1.0f, std::round(bounds.height));

    const UiNineSlice slice = UiPanelSlice();

    // 目标小于两个边距时，九宫格会互相重叠（中心被挤成负数尺寸），画出来是糊的。
    // 退化成"用中心格铺满"：中心是纯色，缩到任何尺寸都还是纯色，只是没有边框。
    // 这是"小按钮底板"必须支持的情形——它比 16px 还窄的时候不配有边框。
    if (w <= 2.0f * m_Inset || h <= 2.0f * m_Inset) {
        Sprite sprite;
        sprite.texture = ctx.atlas;
        sprite.size = {w, h};
        sprite.position = {x + w * 0.5f, y + h * 0.5f};
        sprite.uv = slice.center;
        sprite.tint = m_Tint;
        sprite.layer = ctx.layer;
        sprite.order = ctx.renderer.AllocateOrderRange(1);
        ctx.renderer.DrawSprite(sprite);
        return;
    }

    const float inset = m_Inset;
    const float midWidth = w - 2.0f * inset;
    const float midHeight = h - 2.0f * inset;
    const float right = x + w;
    const float bottom = y + h;

    // 顺序与 UiNineSlice 的字段一一对应，方便对照检查"哪一块用错了 uv"。
    const Rect uvs[9] = {
        slice.topLeft,    slice.top,    slice.topRight,
        slice.left,       slice.center, slice.right,
        slice.bottomLeft, slice.bottom, slice.bottomRight,
    };
    const Quad quads[9] = {
        {x, y, inset, inset},
        {x + inset, y, midWidth, inset},
        {right - inset, y, inset, inset},

        {x, y + inset, inset, midHeight},
        {x + inset, y + inset, midWidth, midHeight},
        {right - inset, y + inset, inset, midHeight},

        {x, bottom - inset, inset, inset},
        {x + inset, bottom - inset, midWidth, inset},
        {right - inset, bottom - inset, inset, inset},
    };

    // 一次要 9 个 order：九块必须各自拿到不同 order，
    // 否则同一行的三块中心 y 相同，排序键里的 y 会把它们的先后重排，
    // 表现为"面板偶尔闪一下边框顺序错乱"。
    const u16 orderBase = ctx.renderer.AllocateOrderRange(9);

    for (int i = 0; i < 9; ++i) {
        // 尺寸为 0 的块不提交。inset 退化成 0 时八个块全是 0 面积，
        // 提交了只是白占顶点、白占排序。
        if (quads[i].width <= 0.0f || quads[i].height <= 0.0f) {
            continue;
        }

        Sprite sprite;
        sprite.texture = ctx.atlas;
        sprite.size = {quads[i].width, quads[i].height};
        sprite.position = {quads[i].x + quads[i].width * 0.5f,
                           quads[i].y + quads[i].height * 0.5f};
        sprite.uv = uvs[i];
        sprite.tint = m_Tint;
        sprite.layer = ctx.layer;
        sprite.order = static_cast<u16>(orderBase + static_cast<u16>(i));
        ctx.renderer.DrawSprite(sprite);
    }
}

} // namespace eva
