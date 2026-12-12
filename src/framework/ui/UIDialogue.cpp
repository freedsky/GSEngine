#include "framework/ui/UIDialogue.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "foundation/TextRenderer.h"
#include "framework/ui/UILabel.h"
#include "framework/ui/UIList.h"
#include "framework/ui/UIPanel.h"
#include "render/Renderer2D.h"
#include "render/Sprite.h"

namespace eva {
namespace {

// 对话框几何。底边固定在 232（屏幕 240 减 8）——有选项时整个框往上长，
// 底边不动，于是对话与选项的视觉重心留在屏幕下半部。
constexpr float kDialogueWidth = 304.0f;
constexpr float kDialogueHeight = 72.0f;
constexpr float kDialogueBottom = 232.0f;
constexpr float kDialoguePad = 12.0f;

// 正文宽度要比对话框窄 16px：右下角那块留给翻页箭头，
// 否则第二行最后一个字会和 ▼ 叠在一起。
constexpr float kTextRightReserve = 16.0f;

constexpr float kChoiceWidth = 140.0f;
constexpr float kChoicePad = 8.0f;
constexpr float kChoiceGap = 4.0f;
constexpr int kMaxChoices = static_cast<int>(UIDialogue::MaxChoiceCount);

constexpr float kCharsPerSecond = 30.0f; // 计划口径：30 字/秒

// 前进一个码位。起点必须是字符首字节——调用方保证。
std::size_t NextCodepoint(std::string_view text, std::size_t index) {
    if (index >= text.size()) {
        return index;
    }
    ++index;
    while (index < text.size() && (static_cast<unsigned char>(text[index]) & 0xC0) == 0x80) {
        ++index;
    }
    return index;
}

// 右下角的翻页提示。纯装饰，不接命中。
//
// 做成独立元素而不是在 UIDialogue::OnDraw 里画：基类的 Draw 是
// "先画自己、再画子节点"，OnDraw 画的东西会被同层的对话框面板盖住。
class ArrowHint final : public UIElement {
public:
    ArrowHint() {
        SetSize({kUiArrowDownRect.width, kUiArrowDownRect.height});
        SetVisible(false);
    }

protected:
    void OnDraw(UIDrawContext& ctx) override {
        if (ctx.atlas == nullptr) {
            return;
        }
        const Rect bounds = WorldBounds();
        Sprite sprite;
        sprite.texture = ctx.atlas;
        sprite.size = {bounds.width, bounds.height};
        sprite.position = {std::round(bounds.x + bounds.width * 0.5f),
                           std::round(bounds.y + bounds.height * 0.5f)};
        sprite.uv = UiToUv(kUiArrowDownRect);
        sprite.tint = kUiColors.cursor;
        sprite.layer = ctx.layer;
        sprite.order = ctx.renderer.AllocateOrderRange(1);
        ctx.renderer.DrawSprite(sprite);
    }

    [[nodiscard]] bool IsHitTestable() const override { return false; }
};

} // namespace

UIDialogue::UIDialogue(TextRenderer& text) : m_TextRenderer(&text) {
    // 对话框是模态组件：焦点在它身上，上下/确认都先到它这里，
    // 再由它转给选项列表。
    SetFocusable(true);
    SetVisible(false);

    auto panel = std::make_unique<UIPanel>();
    panel->SetSize({kDialogueWidth, kDialogueHeight});
    // 吃掉落在自己身上的点击：不要点穿到背后的战场。
    panel->SetHitTestable(true);
    m_Panel = static_cast<UIPanel*>(AddChild(std::move(panel)));

    auto speaker = std::make_unique<UILabel>();
    speaker->SetPosition({kDialoguePad, 2.0f});
    speaker->SetSize({kDialogueWidth - 2.0f * kDialoguePad, kUiLineHeight});
    // 说话人用暖黄色，与正文的中性白拉开一档。
    speaker->SetColor(kUiColors.cursor);
    m_Speaker = static_cast<UILabel*>(m_Panel->AddChild(std::move(speaker)));

    auto body = std::make_unique<UILabel>();
    body->SetPosition({kDialoguePad, 26.0f});
    body->SetSize({kDialogueWidth - 2.0f * kDialoguePad - kTextRightReserve,
                   kUiLineHeight * static_cast<float>(kDialogLines)});
    body->SetWrap(true);
    body->SetColor(kUiColors.text);
    m_Text = static_cast<UILabel*>(m_Panel->AddChild(std::move(body)));

    // 箭头加在正文之后 → 绘制顺序在最后，压在最上面。
    auto arrow = std::make_unique<ArrowHint>();
    m_Arrow = m_Panel->AddChild(std::move(arrow));
    m_Arrow->SetPosition({kDialogueWidth - 18.0f, kDialogueHeight - 14.0f});

    auto choicePanel = std::make_unique<UIPanel>();
    choicePanel->SetSize({kChoiceWidth, 0.0f});
    choicePanel->SetVisible(false);
    m_ChoicePanel = static_cast<UIPanel*>(AddChild(std::move(choicePanel)));

    auto choices = std::make_unique<UIList>();
    choices->SetRowHeight(kUiLineHeight);
    m_Choices = static_cast<UIList*>(m_ChoicePanel->AddChild(std::move(choices)));

    ApplyLayout();
}

void UIDialogue::ShowText(std::string_view speaker, std::string_view text) {
    m_Speaker->SetText(speaker);
    m_Speaker->SetVisible(!speaker.empty());

    // 没有说话人时正文上移，把这 24px 还给文字——否则名牌位置会留一块空白，
    // 在只有旁白的对话框里看起来像"漏了一个名字"。
    m_Text->SetPosition({kDialoguePad, speaker.empty() ? 8.0f : 26.0f});

    RebuildPages(text);
    ShowPage(0);

    m_Event = Event::None;
    SetVisible(true);
    ApplyLayout();
}

void UIDialogue::SetChoices(std::span<const std::string> choices) {
    m_Choices->ClearItems();

    const std::size_t count =
        std::min(choices.size(), static_cast<std::size_t>(kMaxChoices));
    for (std::size_t i = 0; i < count; ++i) {
        m_Choices->AddItem(UIListItem{choices[i], {}, true});
    }

    // 选项一出现，正文就必须完整可读——玩家是看着问题做选择的，
    // 不该先按一下"把字打完"再按一下"选中"。
    // 顺带让"有选项时按确认"的语义统一为"选中"（见 OnConfirm）。
    if (m_Choices->ItemCount() > 0) {
        m_Text->SkipReveal();
    }

    // 选项框刚建出来时可能比对话框还靠上，重排一次让整个组件重新贴住底边。
    ApplyLayout();
}

void UIDialogue::ClearChoices() {
    m_Choices->ClearItems();
    ApplyLayout();
}

void UIDialogue::Hide() {
    SetVisible(false);

    // 顺手清干净，而不是只藏起来。下一次 ShowText 之前如果还留着上一句的字，
    // 事件重新开始时会有那么一帧"旧台词闪一下"。
    m_Speaker->SetText("");
    m_Text->SetText("");
    m_Pages.clear();
    m_PageIndex = 0;

    m_Choices->ClearItems();
    m_Event = Event::None;
    ApplyLayout();
}

bool UIDialogue::HasChoices() const noexcept {
    return m_Choices != nullptr && m_Choices->ItemCount() > 0;
}

int UIDialogue::SelectedChoice() const noexcept {
    if (!HasChoices()) {
        return -1;
    }
    return m_Choices->SelectedIndex();
}

bool UIDialogue::IsRevealDone() const noexcept {
    return m_Text != nullptr && !m_Text->IsRevealing();
}

UIDialogue::Event UIDialogue::ConsumeEvent() noexcept {
    const Event event = m_Event;
    m_Event = Event::None;
    return event;
}

bool UIDialogue::OnConfirm() {
    if (!IsVisible()) {
        return false;
    }

    // 第一下确认的语义是"别磨蹭了，字全出来"——它**不**推进剧情。
    // 玩家想读快点时连按两下是很自然的操作，第二下才该翻页。
    if (m_Text->IsRevealing()) {
        m_Text->SkipReveal();
        return true;
    }

    // 有选项时确认 = 选中。正文打没打完不影响选项可用性。
    if (HasChoices()) {
        if (m_Choices->SelectedIndex() < 0) {
            return true; // 全禁用，什么都不做，但仍算"对话框吃掉了这次按键"
        }
        m_Event = Event::Choice;
        return true;
    }

    // 没选项：还有下一页就翻页，否则通知宿主推进。
    if (m_PageIndex + 1 < m_Pages.size()) {
        ShowPage(m_PageIndex + 1);
        return true;
    }

    m_Event = Event::Advance;
    return true;
}

bool UIDialogue::OnNavigate(int delta) {
    if (!IsVisible() || !HasChoices()) {
        return false;
    }
    if (delta < 0) {
        m_Choices->MoveUp();
    } else if (delta > 0) {
        m_Choices->MoveDown();
    } else {
        return false;
    }
    return true;
}

bool UIDialogue::OnCancel() {
    // 对话框不处理取消。有选项时"取消"该不该等于"不买"、没选项时该不该
    // 中止整个事件——那是剧情层的决定，不是控件的决定。
    return false;
}

void UIDialogue::OnUpdate(float /*dt*/) {
    if (m_Arrow == nullptr) {
        return;
    }

    // 箭头是"还有下一页"的承诺：本页没打完时它提前出现会误导，
    // 有选项时它更是纯噪声（选项框已经占住视线）。
    const bool hasNextPage = m_PageIndex + 1 < m_Pages.size();
    m_Arrow->SetVisible(IsVisible() && hasNextPage && !HasChoices() && !m_Text->IsRevealing());
}

void UIDialogue::RebuildPages(std::string_view text) {
    m_Pages.clear();
    m_PageIndex = 0;

    if (text.empty() || m_TextRenderer == nullptr) {
        return;
    }

    TextStyle style;
    style.wrapWidth = m_Text->Size().x;

    // 逐码位试探：每加一个字测一次"排几行"，超过 kDialogLines 就退回上一个。
    // 一段 40 字的台词约测 40 次，只在 ShowText 时发生一次。
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = start;
        std::size_t fit = start;

        while (end < text.size()) {
            end = NextCodepoint(text, end);
            const TextMetrics metrics =
                m_TextRenderer->Measure(text.substr(start, end - start), style);
            if (metrics.lineCount > kDialogLines) {
                break;
            }
            fit = end;
        }

        // 宽度比一个字还窄时一个码位都放不下：至少推进一个字符，
        // 否则 while (start < size) 会原地打转，成为一个死循环。
        if (fit == start) {
            fit = NextCodepoint(text, start);
        }

        m_Pages.emplace_back(text.substr(start, fit - start));
        start = fit;
    }
}

void UIDialogue::ShowPage(std::size_t index) {
    if (m_Pages.empty()) {
        m_PageIndex = 0;
        m_Text->SetText("");
        return;
    }

    m_PageIndex = std::min(index, m_Pages.size() - 1);

    // 顺序不能反。UILabel::SetText 会看**当下**的 m_RevealSpeed 决定
    // "从第一个字开始打"还是"直接全显"；先 SetText 再设速度的话，
    // 文本已经整段显示出来了，打字机等于没启动（实测就是这么翻的车）。
    m_Text->SetRevealSpeed(kCharsPerSecond);
    m_Text->SetText(m_Pages[m_PageIndex]);
}

void UIDialogue::ApplyLayout() {
    const bool hasChoices = HasChoices();

    if (!hasChoices) {
        m_ChoicePanel->SetVisible(false);
        m_Panel->SetPosition({0.0f, 0.0f});
        SetSize({kDialogueWidth, kDialogueHeight});
        SetPosition({kDialoguePad, kDialogueBottom - kDialogueHeight});
        return;
    }

    const int count = static_cast<int>(m_Choices->ItemCount());
    const float choicesHeight = kChoicePad * 2.0f + kUiLineHeight * static_cast<float>(count);

    m_ChoicePanel->SetVisible(true);
    m_ChoicePanel->SetPosition({0.0f, 0.0f});
    m_ChoicePanel->SetSize({kChoiceWidth, choicesHeight});

    m_Choices->SetPosition({kChoicePad, kChoicePad});
    m_Choices->SetSize({kChoiceWidth - 2.0f * kChoicePad, kUiLineHeight * static_cast<float>(count)});

    m_Panel->SetPosition({0.0f, choicesHeight + kChoiceGap});

    const float totalHeight = choicesHeight + kChoiceGap + kDialogueHeight;
    SetSize({kDialogueWidth, totalHeight});
    SetPosition({kDialoguePad, kDialogueBottom - totalHeight});
}

} // namespace eva
