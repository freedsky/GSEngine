#pragma once

// 对话框：说话人 + 正文（打字机 / 分页）+ 选项框。
//
// ============================================================================
// 为什么对话框自己管分页，而不是让 UILabel 负责
// ============================================================================
//
// TextRenderer 的换行只知道"到宽度就断"，它不知道"一页只放得下 2 行"。
// 对话框必须自己算：一段 40 个字的 NPC 台词要切成两页，翻页时重新打字——
// 这是叙事节奏的一部分（玩家读得完一页，才按下一次确认）。
// 所以 UILabel 只管"这一段字怎么摆"，"哪一段算一页"是这里的事。
//
// 切页用 Measure 逐字试探：从页首开始每加一个码位测一次行数，超过 2 行就回退。
// 一段 40 字大约测 40 次，只在 ShowText 时发生一次，完全不值得优化。
//
// ============================================================================
// 拉模式的事件，而不是回调
// ============================================================================
//
// 确认之后该怎么办（推进事件？读选项？）取决于宿主：现在接 EventRunner，
// 将来可能接剧情脚本或商店。对话框不持有任何 std::function，
// 只把"发生了什么"存起来，由 ConsumeEvent 取走——与 EventRunner::JustFinished
// 同一个风格：没有回调，就没有"回调里又把对话框关了"的悬空风险。
//
// ============================================================================
// 布局：选项框在对话框**上方**长出来
// ============================================================================
//
// 320x240 放不下"正文 2 行 + 选项 4 行"在同一个框里（2*21 + 4*21 > 72）。
// 所以有选项时，选项框贴在对话框上沿往上长，**整个 UIDialogue 的 Size 与
// Position 跟着变**——这样它的矩形永远正好包住看得见的部分，
// 命中测试不会在空白处吃掉点击。
//
// 对话框底边固定在 y=232（屏幕底减 8），HUD 在对话期间由宿主隐藏。

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "framework/ui/UIElement.h"
#include "framework/ui/UITheme.h"

namespace eva {

class UIList;
class UIPanel;
class UILabel;
class TextRenderer;

class UIDialogue : public UIElement {
public:
    // 玩家确认之后发生了什么。拉模式：宿主每帧取一次。
    enum class Event : u8 {
        None = 0,

        // 当前页已经打完、也没有选项 → 宿主可以推进事件（下一页或下一句）。
        Advance,

        // 有选项且被确认 → 宿主读 SelectedChoice()。
        Choice,
    };

    // 注入 TextRenderer 的唯一理由：**切页需要测量**。
    //
    // 绘制可以等 ctx，但"这段字排几行"必须在 ShowText 当时就知道——
    // 否则第一帧要么整段挤进两个行高里，要么得等一次绘制才能算出页数。
    // 选项上限：320x240 上超过 4 项就顶到屏幕顶了。公开出来是因为
    // 宿主需要在**发生截断之前**就知道边界（脚本写了 5 项时该报警，而不是静默丢一项）。
    static constexpr std::size_t MaxChoiceCount = 4;

    explicit UIDialogue(TextRenderer& text);

    // 显示一句话。speaker 为空则不显示名牌。
    //
    // 文本超过一页会自动分页，每页都从第一个字重新打。
    // 重复调用会覆盖上一句（并清掉待取的 Event）。
    void ShowText(std::string_view speaker, std::string_view text);

    // 选项：右侧竖排，最多 4 项（更多的会被截断，因为 320x240 排不下）。
    // 传空列表等于关闭选项框。
    void SetChoices(std::span<const std::string> choices);
    void ClearChoices();

    // 藏起对话框（宿主关闭对话时用）。
    void Hide();

    [[nodiscard]] bool IsShowing() const noexcept { return IsVisible(); }
    [[nodiscard]] bool HasChoices() const noexcept;

    // 没有选项时返回 -1。
    [[nodiscard]] int SelectedChoice() const noexcept;

    // 当前页是否已经打完。有选项时它只反映正文，不代表选项不可操作。
    [[nodiscard]] bool IsRevealDone() const noexcept;

    // 当前是第几页 / 共几页（只给日志与测试看，实机不需要）。
    [[nodiscard]] std::size_t PageIndex() const noexcept { return m_PageIndex; }
    [[nodiscard]] std::size_t PageCount() const noexcept { return m_Pages.size(); }

    // 取走一次确认事件（取即清空）。
    [[nodiscard]] Event ConsumeEvent() noexcept;

protected:
    // 确认：还在打字 → 立刻打完（不产生事件）；打完 → 翻页或产生事件。
    bool OnConfirm() override;

    // 上下键转给选项列表。对话框自己不当焦点容器——
    // 选项列表是它的子节点，但焦点永远在对话框上（父在前，先序查找）。
    bool OnNavigate(int delta) override;

    // 有选项时取消 = 不做事（玩家必须选一项）；没选项时也不做事。
    // 返回 false 让宿主决定"要不要因为取消而中止整个事件"。
    bool OnCancel() override;

    [[nodiscard]] bool IsHitTestable() const override { return true; }

    // 每帧刷新右下角翻页箭头 ▼ 的可见性：只在"本页打完、还有下一页、且没有选项"时出现。
    void OnUpdate(float dt) override;

private:
    void RebuildPages(std::string_view text);
    void ShowPage(std::size_t index);

    // 选项框的有无决定自身尺寸与位置：始终"底边贴 232"。
    void ApplyLayout();

    // 借来的，生命周期由宿主保证（通常是 FieldLayer 的 m_Text）。
    TextRenderer* m_TextRenderer = nullptr;

    UIPanel* m_Panel = nullptr;
    UILabel* m_Speaker = nullptr;
    UILabel* m_Text = nullptr;

    UIPanel* m_ChoicePanel = nullptr;
    UIList* m_Choices = nullptr;

    // 翻页箭头。必须是面板的**子节点**：基类的 Draw 是"先自己、再子节点"，
    // 在 OnDraw 里画的箭头会被同一层的面板盖住。类型定义在 .cpp 里
    // （纯装饰，没有对外接口），这里只存基类指针。
    UIElement* m_Arrow = nullptr;

    std::vector<std::string> m_Pages;
    std::size_t m_PageIndex = 0;

    Event m_Event = Event::None;
};

} // namespace eva
