#include "framework/ui/UILabel.h"

#include <algorithm>
#include <cmath>

namespace eva {
namespace {

// 数 UTF-8 码位。
//
// 不数字节、不数行：打字机的单位必须和 TextStyle::visibleChars 一致（码位），
// 否则中文会"一个字占三格"，英文却正常——这种不对称最难写用例。
// 续字节（10xxxxxx）不算新码位，这是 UTF-8 唯一需要知道的一条规则。
int CountCodePoints(std::string_view text) {
    int count = 0;
    for (const char ch : text) {
        if ((static_cast<unsigned char>(ch) & 0xC0) != 0x80) {
            ++count;
        }
    }
    return count;
}

} // namespace

void UILabel::SetText(std::string_view utf8) {
    m_Text.assign(utf8);
    m_TotalChars = CountCodePoints(m_Text);
    m_MetricsDirty = true;

    if (m_RevealSpeed > 0.0f) {
        // 打字机开着：新文本从第一个字开始。这是对话框反复复用的关键——
        // 同一块标签换一句台词就该重新打一遍，而不是"已经显示完了"。
        m_VisibleChars = 0;
        m_RevealAccum = 0.0f;
    } else {
        m_VisibleChars = -1;
        m_RevealAccum = static_cast<float>(m_TotalChars);
    }
}

void UILabel::SetVisibleChars(int count) noexcept {
    if (count < 0) {
        m_VisibleChars = -1;
        m_RevealAccum = static_cast<float>(m_TotalChars);
        return;
    }
    // 夹到总数：传 999 不该让 visibleChars 变成一个语义外的值，
    // 否则 IsRevealing() 的判断（== total 才算完）会永远为真。
    m_VisibleChars = std::min(count, m_TotalChars);
    m_RevealAccum = static_cast<float>(m_VisibleChars);
}

void UILabel::SetRevealSpeed(float charsPerSecond) noexcept {
    m_RevealSpeed = charsPerSecond > 0.0f ? charsPerSecond : 0.0f;
    // 关掉打字机（<=0）时**不**把可见数拉到全显：突然跳变会让"按 Esc 取消打字"
    // 变成"整段文字闪一下"。要全显请显式调 RevealAll()。
}

void UILabel::SkipReveal() noexcept {
    SetVisibleChars(-1);
}

void UILabel::OnUpdate(float dt) {
    if (m_RevealSpeed <= 0.0f) {
        return; // 瞬显模式：没有要推进的东西
    }
    if (m_VisibleChars < 0 || m_VisibleChars >= m_TotalChars) {
        return; // 已全显
    }

    // 累加**浮点**进度而不是"每帧加 1"：后者在 165fps 下会把 30 字/秒变成 165 字/秒。
    m_RevealAccum += dt * m_RevealSpeed;
    m_VisibleChars = std::min(static_cast<int>(m_RevealAccum), m_TotalChars);
}

void UILabel::OnDraw(UIDrawContext& ctx) {
    // 没字、或者渲染器没绑字体（IsReady 为假）就什么都不画。
    // 不崩、不警告：UI 是"能少画就少画"的层，字体缺失已经在上层报过一次了。
    if (m_Text.empty() || !ctx.text.IsReady()) {
        return;
    }

    const Rect world = WorldBounds();
    if (world.IsEmpty()) {
        return;
    }

    // 换行宽度取元素宽度并取整：小数宽会让排版算出半个像素的行宽，
    // 最后一行可能比上一行少一个字，看起来像"断行位置随机"。
    const float wrapWidth = m_Wrap ? std::round(world.width) : 0.0f;

    // 测量缓存：文本没变、换行宽没变就不重测。
    // 注意 Measure 的入参 style 只有 wrapWidth 有意义，颜色与打字机都不影响尺寸。
    if (m_MetricsDirty || wrapWidth != m_MeasuredWrapWidth) {
        m_Metrics = ctx.text.Measure(m_Text, TextStyle{.wrapWidth = wrapWidth});
        m_MeasuredWrapWidth = wrapWidth;
        m_MetricsDirty = false;
    }

    // 对齐：文本块整体对到元素矩形里。
    // 水平不用 TextStyle::align —— 那个是"文本块内部按 wrapWidth 对齐"，
    // 参照系不同，混用会得到"居中却偏左一个字距"。
    float offsetX = 0.0f;
    if (m_Align == TextAlign::Center) {
        offsetX = (world.width - m_Metrics.size.x) * 0.5f;
    } else if (m_Align == TextAlign::Right) {
        offsetX = world.width - m_Metrics.size.x;
    }

    float offsetY = 0.0f;
    if (m_VAlign == UIVerticalAlign::Center) {
        offsetY = (world.height - m_Metrics.size.y) * 0.5f;
    }

    // 落到整像素：字形落在半像素上时，NEAREST 会把 1px 的笔画采成 0 或 2px，
    // 表现为某些字"胖了一号"。这与 UIPanel 的取整是同一条规矩。
    const glm::vec2 topLeft{std::round(world.x + offsetX), std::round(world.y + offsetY)};

    TextStyle style;
    style.color = m_Color;
    style.wrapWidth = wrapWidth;
    style.visibleChars = m_VisibleChars;
    style.layer = ctx.layer;

    ctx.text.Draw(ctx.renderer, m_Text, topLeft, style);
}

} // namespace eva
