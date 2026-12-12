#pragma once

// 数值条：HP / MP / 经验 / Boss 血条。一个凹槽 + 一段按比例填充。
//
// ============================================================================
// 为什么只有两种 quad：槽用 9-slice，填充用单块拉伸
// ============================================================================
//
// 凹槽的边框必须保持 1px（图集里 bar_slot 是 1px 边 + 深色内槽）。整块拉伸
// 会把左右两条 1px 边横向拉成 6px 粗边，远看像给血条镶了个厚边。
// 所以槽走 9-slice（inset=1，复用 UIPanel 的那套切法）。
//
// 填充是**纯白**，拉伸不会出现任何纹理问题——它本来就没有图案。
// 颜色由 tint 乘上去：一份像素出 HP 红、MP 蓝、Boss 紫，不必各画一张。
//
// ============================================================================
// 像素取整与"至少 1px"
// ============================================================================
//
// 填充宽度按 round 取整：320x240 下血条总宽往往只有 60~120px，小数像素会让
// 相邻两帧的宽度来回跳，看起来像"血条在呼吸"。取整后台阶是 1px，稳定。
//
// 但 ratio > 0 时宽度至少给 1px。血条只剩 0.4px 被 round 成 0 的话，
// 画面是"满血条空了，人还活着"——比"一丝血"更像 bug。

#include <glm/vec4.hpp>

#include "framework/ui/UIElement.h"
#include "framework/ui/UITheme.h"

namespace eva {

class UIBar : public UIElement {
public:
    UIBar() = default;

    // 值超出 [0, max] 会被夹住，不抛不告警：血量的合法范围由战斗逻辑保证，
    // UI 再报一次警只会在 165fps 下刷屏。max <= 0 时比例按 0 处理。
    void SetValue(float value) noexcept { m_Value = value; }
    void SetMaxValue(float maxValue) noexcept { m_MaxValue = maxValue; }

    // 一起设，避免中间态（先设 value=30 后设 max=30 时，一帧内会出现 100% 的假象）。
    void SetRange(float value, float maxValue) noexcept {
        m_Value = value;
        m_MaxValue = maxValue;
    }

    [[nodiscard]] float Value() const noexcept { return m_Value; }
    [[nodiscard]] float MaxValue() const noexcept { return m_MaxValue; }
    [[nodiscard]] float Ratio() const noexcept;

    // 填充色。默认跟主题里的 HP 红；MP 条传 kUiColors.barMp 即可。
    void SetFillColor(const glm::vec4& color) noexcept { m_FillColor = color; }
    [[nodiscard]] const glm::vec4& FillColor() const noexcept { return m_FillColor; }

    // 只画填充、不画槽（"经验条"这类不需要边框的场合）。
    void SetSlotVisible(bool visible) noexcept { m_SlotVisible = visible; }

    // 填充相对槽的内缩。默认 1：刚好让开槽的 1px 边框。
    void SetPadding(float padding) noexcept { m_Padding = padding; }
    [[nodiscard]] float Padding() const noexcept { return m_Padding; }

protected:
    void OnDraw(UIDrawContext& ctx) override;

    // 血条是纯显示件。让它吃命中，点在血条上就成了"点中了什么东西"，
    // 会挡住下层真正可点的元素。
    [[nodiscard]] bool IsHitTestable() const override { return false; }

private:
    float m_Value = 0.0f;
    float m_MaxValue = 1.0f;

    glm::vec4 m_FillColor = kUiColors.barHp;
    bool m_SlotVisible = true;
    float m_Padding = 1.0f;
};

} // namespace eva
