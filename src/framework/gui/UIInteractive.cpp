#include "framework/gui/UIInteractive.h"

#include <algorithm>

#include "framework/Components.h"
#include "framework/gui/UISystem.h"

namespace gs::gui {
namespace {

glm::vec4 StateTintRatio(const glm::vec4& stateColor, const glm::vec4& baseColor) {
    const auto ratio = [](float numerator, float denominator) {
        if (denominator <= 1e-4f) {
            return 1.0f;
        }
        return std::clamp(numerator / denominator, 0.0f, 2.0f);
    };
    return glm::vec4{ratio(stateColor.r, baseColor.r), ratio(stateColor.g, baseColor.g),
                     ratio(stateColor.b, baseColor.b), ratio(stateColor.a, baseColor.a)};
}

} // namespace

UIInteractionState UIInteractive::State(const EntityId& id) const {
    if (!interactable) {
        return UIInteractionState::Disabled;
    }
    if (UISystem::IsPressed(id)) {
        return UIInteractionState::Pressed;
    }
    if (UISystem::IsHovered(id)) {
        return UIInteractionState::Highlighted;
    }
    return UIInteractionState::Normal;
}

glm::vec4 UIInteractive::StateColor(const EntityId& id) const {
    switch (State(id)) {
    case UIInteractionState::Highlighted:
        return highlightedColor;
    case UIInteractionState::Pressed:
        return pressedColor;
    case UIInteractionState::Disabled:
        return disabledColor;
    case UIInteractionState::Normal:
    default:
        return normalColor;
    }
}

glm::vec4 UIInteractive::StateTint(const EntityId& id) const {
    return StateTintRatio(StateColor(id), normalColor);
}

void UIInteractive::ToJson(nlohmann::json& out) const {
    out["interactable"] = interactable;
    component_detail::WriteColor(out, "normalColor", normalColor);
    component_detail::WriteColor(out, "highlightedColor", highlightedColor);
    component_detail::WriteColor(out, "pressedColor", pressedColor);
    component_detail::WriteColor(out, "disabledColor", disabledColor);
}

bool UIInteractive::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    component_detail::ReadBool(in, "interactable", interactable);
    component_detail::ReadColor(in, "normalColor", normalColor);
    component_detail::ReadColor(in, "highlightedColor", highlightedColor);
    component_detail::ReadColor(in, "pressedColor", pressedColor);
    component_detail::ReadColor(in, "disabledColor", disabledColor);
    return true;
}

} // namespace gs::gui
