#pragma once

// 9-slice 面板：UI 里所有"一块底"的东西——对话框背板、菜单框、提示条。
//
// 为什么是 9 个 quad 而不是一个拉伸的 sprite
// -------------------------------------------
// 面板的边框必须保持 1px 粗细。整块拉伸会把边角一起拉长，得到"框线在长边
// 变粗、在短边变细"的畸形。九宫格把四角固定、四边单向拉伸、中心双向拉伸，
// 于是面板可以是任意尺寸，边框永远是 1px。
//
// 这个前提由 tools/gen_ui_atlas.py 的断言保证：边中段同色、中心纯色、
// 四角完整。素材侧不满足时，这里画得再对也会出条纹。

#include <glm/vec4.hpp>

#include "framework/ui/UIElement.h"
#include "framework/ui/UITheme.h"

namespace eva {

class UIPanel : public UIElement {
public:
    UIPanel() = default;

    // 九宫格边距。默认取主题值（8px）；一般不用改，
    // 只有"用同一张图集画一个小按钮底板"时会想调小。
    void SetInset(float inset) noexcept { m_Inset = inset; }
    [[nodiscard]] float Inset() const noexcept { return m_Inset; }

    // 整块面板的调色。图集本身已经是"深蓝底 + 银白框"，
    // 纯白 = 原样显示；要禁用态就把 alpha 调低，不必另画一张灰面板。
    void SetTint(const glm::vec4& tint) noexcept { m_Tint = tint; }
    [[nodiscard]] const glm::vec4& Tint() const noexcept { return m_Tint; }

    // 面板要不要**吃**鼠标/触摸命中。
    //
    // 默认 false：装饰性底板不该挡住下层的按钮。
    // 模态对话框要设 true——它必须吃掉落在自己身上的点击，
    // 否则点穿到背后的战场上（FF 里点着对话框把角色走出去，是经典 bug）。
    void SetHitTestable(bool hitTestable) noexcept { m_HitTestable = hitTestable; }

protected:
    void OnDraw(UIDrawContext& ctx) override;
    [[nodiscard]] bool IsHitTestable() const override { return m_HitTestable; }

private:
    float m_Inset = kUiPanelInset;
    glm::vec4 m_Tint{1.0f, 1.0f, 1.0f, 1.0f};
    bool m_HitTestable = false;
};

} // namespace eva
