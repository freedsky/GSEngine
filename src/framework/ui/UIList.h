#pragma once

// 纵向列表：菜单选项、道具栏、商店货架。光标 + 每行文本（可带右侧附加值）。
//
// ============================================================================
// 为什么列表自己画文本，而不是塞一堆 UILabel 子节点
// ============================================================================
//
// 列表的每一行是**数据**，不是组件：它没有自己的可见性、焦点、子节点，
// 也从不单独更新。为 5 个选项造 5 个 UILabel，每次换菜单就要清空重建，
// 还得在增删时同步光标索引——把简单问题做成了生命周期问题。
//
// 这里直接调 TextRenderer：一屏最多十几行，每行测量一次的开销可以忽略，
// 而换来的是"条目 = 一个结构体"，增删改索引都是普通容器操作。
//
// UILabel 的位置仍然不可替代：它管的是"一块会打字机、会换行、会对齐的文本"，
// 那是对话框正文的活。两者是并列组件，不是上下级。
//
// ============================================================================
// 骨架范围（M6.5）
// ============================================================================
//
// 已做：条目增删、选中索引夹取、上下移动（跳过禁用项、可选循环）、
//       光标与文本绘制、右侧附加值右对齐、按高度裁剪可见行数。
//
// 未做（等 UIManager / M6.6）：
//   - 不读键盘：MoveUp/MoveDown 由调用方（将来的 UIManager）驱动，
//     UI 层不认识 InputAction，也就能脱离窗口做单测；
//   - 不做滚动：选中项落到可见区外时不会自动平移，等对话框定高之后再补；
//   - 不吃点击：骨架只支持键盘导航。

#include <cstddef>
#include <string>
#include <vector>

#include "framework/ui/UIElement.h"
#include "framework/ui/UITheme.h"

namespace eva {

struct UIListItem {
    std::string text;

    // 右侧附加值：价格、数量、等级。空串 = 不画。
    // 右对齐到列表右边，所以长文本可能与它重叠——骨架不管，
    // 那属于"内容排版"而不是"列表逻辑"。
    std::string suffix;

    // 禁用项灰显，并且被 MoveUp/MoveDown 跳过。
    // 商店里"钱不够"的货就该是这个状态，而不是让玩家选一个必然失败的项。
    bool enabled = true;
};

class UIList : public UIElement {
public:
    // 构造时把自己标成可聚焦：列表的存在意义就是"接受导航"，
    // 要求调用方记得补一句 SetFocusable(true) 只会制造"列表键按不动"的悬案。
    UIList();

    // ---- 条目 ----
    //
    // 新增条目时如果当前没有选中项（-1），自动选中这个新条目（仅当它可用）。
    // 这条让"建完列表就能直接按确认"成立，不必再手动 SetSelectedIndex(0)。
    void AddItem(UIListItem item);
    void ClearItems();

    [[nodiscard]] std::size_t ItemCount() const noexcept { return m_Items.size(); }

    // 越界返回静态空项（text 为空、enabled=false），不抛异常。
    [[nodiscard]] const UIListItem& Item(std::size_t index) const noexcept;

    // ---- 选中 ----
    //
    // 夹取到 [0, count-1]；count == 0 时置 -1。
    // **不检查 enabled**：显式指定索引是调用方的意图，例如"商店默认停在第一件货"。
    void SetSelectedIndex(int index) noexcept;
    [[nodiscard]] int SelectedIndex() const noexcept { return m_Selected; }

    // 没有选中时返回 nullptr。**返回值在 AddItem/ClearItems 之后可能失效**，
    // 别把它存起来跨帧用。
    [[nodiscard]] const UIListItem* SelectedItem() const noexcept;

    // 返回是否真的移动了。全部禁用 / 空列表 / 已经顶到边界（不循环时）都返回 false，
    // 调用方可以拿它决定要不要播音效——"按了但没动"不该有声音。
    bool MoveUp() noexcept;
    bool MoveDown() noexcept;

    // 循环：最后一项按"下"回到第一项。默认 true，与 JRPG 菜单一致。
    void SetWrap(bool wrap) noexcept { m_Wrap = wrap; }
    [[nodiscard]] bool Wrap() const noexcept { return m_Wrap; }

    // ---- 布局 ----
    //
    // 行高默认取主题的行高（21）。调大只会让行距变松，文本仍贴行顶。
    void SetRowHeight(float rowHeight) noexcept { m_RowHeight = rowHeight; }
    [[nodiscard]] float RowHeight() const noexcept { return m_RowHeight; }

    // 文本相对列表左边界的缩进。默认 12 = 光标 8px + 4px 间隙。
    void SetTextIndent(float indent) noexcept { m_TextIndent = indent; }
    [[nodiscard]] float TextIndent() const noexcept { return m_TextIndent; }

    // 可见行数 = floor(高度 / 行高)。高度由调用方 SetSize 决定，不做滚动。
    [[nodiscard]] int VisibleRowCount() const noexcept;

protected:
    void OnDraw(UIDrawContext& ctx) override;

    // 上下键直接映射到 MoveUp/MoveDown。
    //
    // 返回 true 的语义是"**消费**"，不是"动成功"：已经顶到边界时也消费，
    // 因为此刻按上下键不该再往下传给别的组件（否则焦点在列表上按上键
    // 却触发了外层面板的某个默认项）。要不要播音效看 MoveUp/MoveDown 的返回值。
    bool OnNavigate(int delta) override;

    // 骨架只支持键盘导航，点不中它。
    [[nodiscard]] bool IsHitTestable() const override { return false; }

private:
    // 从 from 出发朝 delta（+1/-1）找下一个可用条目。
    // 找不到（全禁用、撞到边界且不循环）时不动并返回 false。
    bool Advance(int delta) noexcept;

    std::vector<UIListItem> m_Items;
    int m_Selected = -1;
    bool m_Wrap = true;

    float m_RowHeight = kUiLineHeight;
    float m_TextIndent = 12.0f;
};

} // namespace eva
