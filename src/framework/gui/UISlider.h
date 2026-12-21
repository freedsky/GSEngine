#pragma once

#include <functional>
#include <string_view>

#include <glm/glm.hpp>

#include "framework/gui/UIInteractive.h"

namespace gs::gui {

// UISlider：水平滑条（轨道 + 填充两块 quad）；按下/拖动改 value。
// 值变化发生在指针事件回调里，不依赖每帧 Update，也不改实体结构。
class UISlider final : public UIInteractive {
public:
    UISlider();

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UISlider"; }

    float value = 0.0f;
    float minValue = 0.0f;
    float maxValue = 1.0f;
    glm::vec4 fillColor{0.25f, 0.45f, 0.80f, 1.0f};

    std::function<void(float)> onValueChanged; // 运行时回调，不序列化

    void DrawVisual(GuiRenderContext& ctx, const Rect& rect, const EntityId& id,
                    bool hasGraphic) const override;
    void OnPointerDown(const UIInteractionContext& ctx) override;
    void OnPointerDrag(const UIInteractionContext& ctx) override;
    void OnPointerUp(const UIInteractionContext& ctx, bool clicked) override;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;

private:
    void ApplyPointer(const UIInteractionContext& ctx);
    [[nodiscard]] float NormalizedValue() const noexcept;
};

} // namespace gs::gui
