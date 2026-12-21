#pragma once

#include <functional>
#include <string_view>

#include "framework/gui/UIInteractive.h"

namespace gs::gui {

// UIToggleGroup：挂在 Toggle 的父实体上，使同父的 UIToggle 互斥（Unity ToggleGroup 语义）。
class UIToggleGroup final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIToggleGroup"; }

    // false（Unity 默认）：必须始终有一个开关处于选中态，点击当前选中项不取消。
    bool allowSwitchOff = false;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

// UIToggle：开关；父实体带 UIToggleGroup 时与同父兄弟互斥。
// 无 UGraphic 时自绘方框 + 选中内块；带 UGraphic 时状态色给底图染色，仅叠加选中标记。
class UIToggle final : public UIInteractive {
public:
    UIToggle();

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIToggle"; }

    bool isOn = false;
    glm::vec4 checkColor{1.0f, 1.0f, 1.0f, 1.0f};

    std::function<void(bool)> onValueChanged; // 运行时回调，不序列化

    void DrawVisual(GuiRenderContext& ctx, const Rect& rect, const EntityId& id,
                    bool hasGraphic) const override;
    void OnClick(const UIInteractionContext& ctx) override;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
