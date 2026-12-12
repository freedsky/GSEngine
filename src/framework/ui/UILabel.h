#pragma once

// 文本标签：把一段 UTF-8 文本摆进 UIElement 的矩形里。
//
// 它不自己排版——排版全交给 TextRenderer（那是 M3 就打磨过的：
// 行首禁则、按字断行、码位计数）。UILabel 只做 UI 这一层才关心的事：
//
//   - 对齐：把"文本块尺寸"对到"元素矩形"里（左/中/右、顶/中）；
//   - 打字机：只画前 N 个码位，按秒推进；
//   - 测量缓存：Measure 每帧对每个标签调一次太贵，文本没变就不重测。
//
// 为什么不用 TextStyle::align
// -------------------------
// 那个 align 是"文本块内部"的对齐（wrapWidth 之内），而 UI 要的是
// "文本块整体对到元素矩形里"。两件事的参照系不同，混用会出现
// "左对齐却离左边有一个字距"这种偏移。所以这里自己算 offsetX。

#include <string>
#include <string_view>

#include <glm/vec4.hpp>

#include "foundation/TextRenderer.h"
#include "framework/ui/UIElement.h"

namespace eva {

// 垂直对齐。水平方向复用 TextRenderer 的 TextAlign（Left/Center/Right），
// 因为那两个名字已经在那儿了，再造一套 TextHAlign 只会让人查两处。
enum class UIVerticalAlign : u8 {
    Top = 0,
    Center = 1,
};

class UILabel : public UIElement {
public:
    UILabel() = default;

    // 文本（UTF-8）。'\n' 强制换行；是否自动换行看 SetWrap。
    // 换了文本会重算码位数并把打字机**拨回开头**（见 .cpp）。
    void SetText(std::string_view utf8);
    [[nodiscard]] const std::string& Text() const noexcept { return m_Text; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_Text.empty(); }

    void SetColor(const glm::vec4& color) noexcept { m_Color = color; }
    [[nodiscard]] const glm::vec4& Color() const noexcept { return m_Color; }

    void SetHorizontalAlign(TextAlign align) noexcept { m_Align = align; }
    void SetVerticalAlign(UIVerticalAlign align) noexcept { m_VAlign = align; }

    // 自动换行：宽度取 Size().x。关掉时只在 '\n' 处断行。
    void SetWrap(bool wrap) noexcept { m_Wrap = wrap; }
    [[nodiscard]] bool Wrap() const noexcept { return m_Wrap; }

    // ---- 打字机 ----
    //
    // visibleChars 的单位是**码位**（"你好"是 2，不是 6），与 TextStyle 一致。
    // -1 = 全显；这是默认值，所以普通的静态标签不需要碰它。
    void SetVisibleChars(int count) noexcept;
    void RevealAll() noexcept { SetVisibleChars(-1); }

    [[nodiscard]] int VisibleChars() const noexcept { return m_VisibleChars; }
    [[nodiscard]] int TotalChars() const noexcept { return m_TotalChars; }
    // 还在逐字显示（给调用方判断"要等到什么时候才能翻页"）。
    [[nodiscard]] bool IsRevealing() const noexcept {
        return m_VisibleChars >= 0 && m_VisibleChars < m_TotalChars;
    }

    // 每秒显示多少码位；<= 0 表示瞬间显示（默认）。
    void SetRevealSpeed(float charsPerSecond) noexcept;
    [[nodiscard]] float RevealSpeed() const noexcept { return m_RevealSpeed; }

    // 立刻把剩余字符全部显示（玩家按键加速时用）。
    void SkipReveal() noexcept;

protected:
    void OnUpdate(float dt) override;
    void OnDraw(UIDrawContext& ctx) override;

private:
    std::string m_Text;
    int m_TotalChars = 0;

    glm::vec4 m_Color{0.94f, 0.96f, 1.00f, 1.0f};
    TextAlign m_Align = TextAlign::Left;
    UIVerticalAlign m_VAlign = UIVerticalAlign::Top;
    bool m_Wrap = false;

    int m_VisibleChars = -1;
    float m_RevealSpeed = 0.0f;
    float m_RevealAccum = 0.0f;

    // 测量缓存。键是"文本 + 换行宽度"，打字机不参与——
    // 逐字显示时对话框尺寸不该跟着跳（TextRenderer::Measure 也明确不管 visibleChars）。
    TextMetrics m_Metrics;
    float m_MeasuredWrapWidth = -1.0f;
    bool m_MetricsDirty = true;
};

} // namespace eva
