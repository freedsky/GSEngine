#include "framework/ui/UIList.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "foundation/TextRenderer.h"
#include "render/Renderer2D.h"
#include "render/Sprite.h"

namespace eva {
namespace {

// 越界查询的返回值。静态对象、永不修改，调用方拿到的引用可以安全读。
// 显式禁用：一条"不存在"的条目不该是可用的——用默认构造的话 enabled 会是 true，
// 调用方稍一疏忽就会把空项当成能点的选项。
const UIListItem kEmptyItem{"", "", false};

} // namespace

UIList::UIList() {
    SetFocusable(true);
}

void UIList::AddItem(UIListItem item) {
    m_Items.push_back(std::move(item));

    // 第一个可用条目自动获得选中。"建完列表就能按确认"是这个组件最基本的期望，
    // 不该要求调用方记得补一句 SetSelectedIndex(0)。
    if (m_Selected < 0 && m_Items.back().enabled) {
        m_Selected = static_cast<int>(m_Items.size()) - 1;
    }
}

void UIList::ClearItems() {
    m_Items.clear();
    m_Selected = -1;
}

const UIListItem& UIList::Item(std::size_t index) const noexcept {
    if (index >= m_Items.size()) {
        return kEmptyItem;
    }
    return m_Items[index];
}

void UIList::SetSelectedIndex(int index) noexcept {
    if (m_Items.empty()) {
        m_Selected = -1;
        return;
    }
    m_Selected = std::clamp(index, 0, static_cast<int>(m_Items.size()) - 1);
}

const UIListItem* UIList::SelectedItem() const noexcept {
    if (m_Selected < 0 || static_cast<std::size_t>(m_Selected) >= m_Items.size()) {
        return nullptr;
    }
    return &m_Items[static_cast<std::size_t>(m_Selected)];
}

bool UIList::MoveUp() noexcept {
    return Advance(-1);
}

bool UIList::MoveDown() noexcept {
    return Advance(+1);
}

bool UIList::OnNavigate(int delta) {
    // 空列表不消费：没有选项可导航时，上下键应该继续往外走
    // （例如外层面板用上下键切换区域），而不是被一个空框吞掉。
    if (m_Items.empty()) {
        return false;
    }

    if (delta < 0) {
        MoveUp();
    } else if (delta > 0) {
        MoveDown();
    } else {
        return false;
    }

    return true;
}

int UIList::VisibleRowCount() const noexcept {
    if (m_RowHeight <= 0.0f) {
        return 0;
    }
    const float height = Size().y;
    if (height <= 0.0f) {
        return 0;
    }
    // +1e-4：21 * 2 在 float 里未必精确等于 42，差一个 ulp 就会少算一行。
    return static_cast<int>(std::floor(height / m_RowHeight + 1.0e-4f));
}

bool UIList::Advance(int delta) noexcept {
    const int count = static_cast<int>(m_Items.size());
    if (count == 0) {
        return false;
    }

    const int start = m_Selected;
    int index = start;

    // 最多绕一圈。全禁用时循环会自然走完 count 步然后返回 false，
    // 不需要单独探测 "enabled 的数量"。
    for (int step = 0; step < count; ++step) {
        index += delta;

        if (index >= count) {
            if (!m_Wrap) {
                return false; // 到底了，不动
            }
            index = 0;
        } else if (index < 0) {
            if (!m_Wrap) {
                return false;
            }
            index = count - 1;
        }

        if (m_Items[static_cast<std::size_t>(index)].enabled) {
            m_Selected = index;

            // 只有一项可用时会绕回自己：索引变了但视觉上没动，仍算"没动"。
            return index != start;
        }
    }

    return false; // 一条可用的都没有
}

void UIList::OnDraw(UIDrawContext& ctx) {
    // 没字体就什么都画不出来；光标单独画也没有意义（列表本来就是文本）。
    if (ctx.atlas == nullptr || !ctx.text.IsReady() || m_Items.empty()) {
        return;
    }

    const Rect bounds = WorldBounds();
    if (bounds.IsEmpty()) {
        return;
    }

    // 与面板、血条同一套像素对齐：文本块左上角落在半像素上时，
    // 16px 雅黑的横笔画会被 NEAREST 采样成一条虚一条实。
    const float x = std::round(bounds.x);
    const float y = std::round(bounds.y);
    const float width = std::round(bounds.width);

    const int rows =
        std::min(VisibleRowCount(), static_cast<int>(m_Items.size()));

    for (int i = 0; i < rows; ++i) {
        const UIListItem& item = m_Items[static_cast<std::size_t>(i)];
        const float rowY = std::round(y + static_cast<float>(i) * m_RowHeight);

        TextStyle style;
        style.color = item.enabled ? kUiColors.text : kUiColors.textDim;
        style.layer = ctx.layer;

        ctx.text.Draw(ctx.renderer, item.text, {x + m_TextIndent, rowY}, style);

        if (!item.suffix.empty()) {
            const TextMetrics metrics = ctx.text.Measure(item.suffix, style);
            const float suffixX = std::round(x + width - metrics.size.x);
            ctx.text.Draw(ctx.renderer, item.suffix, {suffixX, rowY}, style);
        }
    }

    // ---- 光标 ----
    // 只画可见区内的：选中项在裁剪之外时画出来会浮在列表下方，
    // 比"看不见光标"更让人困惑。滚动留给 M6.6。
    if (m_Selected >= 0 && m_Selected < rows) {
        const float rowY = std::round(y + static_cast<float>(m_Selected) * m_RowHeight);
        const float centerY = std::round(rowY + m_RowHeight * 0.5f);

        Sprite cursor;
        cursor.texture = ctx.atlas;
        cursor.size = {kUiCursorRect.width, kUiCursorRect.height};
        cursor.position = {std::round(x + kUiCursorRect.width * 0.5f), centerY};
        cursor.uv = UiToUv(kUiCursorRect);
        cursor.tint = kUiColors.cursor;
        cursor.layer = ctx.layer;
        cursor.order = ctx.renderer.AllocateOrderRange(1);
        ctx.renderer.DrawSprite(cursor);
    }
}

} // namespace eva
