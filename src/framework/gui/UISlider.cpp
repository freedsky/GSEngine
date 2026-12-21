#include "framework/gui/UISlider.h"

#include <algorithm>
#include <format>

#include "core/Log.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/gui/GuiRender.h"
#include "framework/gui/UISystem.h"

namespace gs::gui {
namespace {

float ClampToRange(const UISlider& slider, float candidate) {
    if (slider.maxValue <= slider.minValue) {
        return slider.minValue;
    }
    return std::clamp(candidate, slider.minValue, slider.maxValue);
}

} // namespace

UISlider::UISlider() {
    normalColor = glm::vec4{0.18f, 0.22f, 0.28f, 1.0f};
    highlightedColor = glm::vec4{0.24f, 0.29f, 0.36f, 1.0f};
    pressedColor = glm::vec4{0.12f, 0.15f, 0.20f, 1.0f};
    disabledColor = glm::vec4{0.26f, 0.26f, 0.26f, 1.0f};
}

float UISlider::NormalizedValue() const noexcept {
    if (maxValue <= minValue) {
        return 0.0f;
    }
    return std::clamp((value - minValue) / (maxValue - minValue), 0.0f, 1.0f);
}

void UISlider::DrawVisual(GuiRenderContext& ctx, const Rect& rect, const EntityId& id,
                          bool hasGraphic) const {
    if (!ctx.HasRenderer() || rect.IsEmpty()) {
        return;
    }
    const u16 baseOrder = ctx.AllocateOrders(hasGraphic ? 1 : 2);
    if (!hasGraphic) {
        ctx.SubmitQuad(rect, Rect{0.0f, 0.0f, 1.0f, 1.0f}, nullptr, StateColor(id), baseOrder);
    }
    const float fillWidth = rect.width * NormalizedValue();
    if (fillWidth > 0.0f) {
        const Rect fill{rect.x, rect.y, fillWidth, rect.height};
        ctx.SubmitQuad(fill, Rect{0.0f, 0.0f, 1.0f, 1.0f}, nullptr, fillColor,
                       static_cast<u16>(baseOrder + (hasGraphic ? 0 : 1)));
    }
}

void UISlider::ApplyPointer(const UIInteractionContext& ctx) {
    if (ctx.rect.width <= 0.0f) {
        return;
    }
    const float normalized = std::clamp((ctx.pointer.x - ctx.rect.x) / ctx.rect.width, 0.0f, 1.0f);
    const float newValue = ClampToRange(*this, minValue + normalized * (maxValue - minValue));
    if (newValue == value) {
        return;
    }
    value = newValue;
    if (onValueChanged) {
        onValueChanged(value);
    }
}

void UISlider::OnPointerDown(const UIInteractionContext& ctx) {
    ApplyPointer(ctx);
}

void UISlider::OnPointerDrag(const UIInteractionContext& ctx) {
    ApplyPointer(ctx);
}

void UISlider::OnPointerUp(const UIInteractionContext& ctx, bool clicked) {
    GS_UNUSED(clicked);
    ApplyPointer(ctx);
    GS_LOG_INFO("UI 交互: 滑条 '{}' 值={:.3f}（范围 {:.3f}..{:.3f}）", ctx.owner.name, value,
                minValue, maxValue);
}

void UISlider::ToJson(nlohmann::json& out) const {
    UIInteractive::ToJson(out);
    out["value"] = value;
    out["min"] = minValue;
    out["max"] = maxValue;
    component_detail::WriteColor(out, "fillColor", fillColor);
}

bool UISlider::FromJson(const nlohmann::json& in) {
    if (!UIInteractive::FromJson(in)) {
        return false;
    }
    component_detail::ReadFloat(in, "value", value);
    component_detail::ReadFloat(in, "min", minValue);
    component_detail::ReadFloat(in, "max", maxValue);
    value = ClampToRange(*this, value);
    component_detail::ReadColor(in, "fillColor", fillColor);
    return true;
}

} // namespace gs::gui
