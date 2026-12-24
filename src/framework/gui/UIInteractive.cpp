#include "framework/gui/UIInteractive.h"

#include <algorithm>
#include <chrono>

#include "framework/Components.h"
#include "framework/gui/UISystem.h"

namespace gs::gui {
namespace {

double NowSeconds() {
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point start = Clock::now();
    return std::chrono::duration<double>(Clock::now() - start).count();
}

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
    const UIInteractionState st = State(id);
    glm::vec4 target;
    switch (st) {
    case UIInteractionState::Highlighted:
        target = highlightedColor;
        break;
    case UIInteractionState::Pressed:
        target = pressedColor;
        break;
    case UIInteractionState::Disabled:
        target = disabledColor;
        break;
    case UIInteractionState::Normal:
    default:
        target = normalColor;
        break;
    }
    if (transition != UITransitionMode::Tween) {
        return target;
    }
    const double now = NowSeconds();
    if (!tweenInit) {
        tweenInit = true;
        tweenLastState = st;
        tweenLastTarget = target;
        tweenFromColor = target;
        tweenEnterSeconds = now;
        return target;
    }
    if (st != tweenLastState) {
        const double dur0 = tweenDurationSeconds > 0.0001f ? tweenDurationSeconds : 0.0001f;
        float pu = static_cast<float>(std::clamp((now - tweenEnterSeconds) / dur0, 0.0, 1.0));
        pu = pu * pu * (3.0f - 2.0f * pu);
        tweenFromColor = glm::mix(tweenFromColor, tweenLastTarget, pu);
        tweenLastState = st;
        tweenLastTarget = target;
        tweenEnterSeconds = now;
    }
    const double dur = tweenDurationSeconds > 0.0001f ? tweenDurationSeconds : 0.0001f;
    float u = static_cast<float>(std::clamp((now - tweenEnterSeconds) / dur, 0.0, 1.0));
    u = u * u * (3.0f - 2.0f * u);
    return glm::mix(tweenFromColor, target, u);
}

const char* UITransitionModeToString(UITransitionMode mode) noexcept {
    switch (mode) {
    case UITransitionMode::SpriteSwap:
        return "spriteSwap";
    case UITransitionMode::Tween:
        return "tween";
    case UITransitionMode::ColorTint:
    default:
        return "colorTint";
    }
}

bool ParseUITransitionMode(std::string_view text, UITransitionMode& out) noexcept {
    if (text == "colorTint" || text == "color") {
        out = UITransitionMode::ColorTint;
        return true;
    }
    if (text == "spriteSwap" || text == "sprite") {
        out = UITransitionMode::SpriteSwap;
        return true;
    }
    if (text == "tween") {
        out = UITransitionMode::Tween;
        return true;
    }
    return false;
}

const gs::ITexture* UIInteractive::SpriteForState(UIInteractionState state) const {
    switch (state) {
    case UIInteractionState::Highlighted:
        return highlightedTexture != nullptr ? highlightedTexture : normalTexture;
    case UIInteractionState::Pressed:
        return pressedTexture != nullptr ? pressedTexture : normalTexture;
    case UIInteractionState::Disabled:
        return disabledTexture != nullptr ? disabledTexture : normalTexture;
    case UIInteractionState::Normal:
    default:
        return normalTexture;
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
    out["transition"] = UITransitionModeToString(transition);
    out["tween"] = tweenDurationSeconds;
    out["normalSprite"] = normalSprite;
    out["highlightedSprite"] = highlightedSprite;
    out["pressedSprite"] = pressedSprite;
    out["disabledSprite"] = disabledSprite;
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
    if (const auto it = in.find("transition"); it != in.end() && it->is_string()) {
        UITransitionMode parsed = transition;
        if (ParseUITransitionMode(it->get<std::string>(), parsed)) {
            transition = parsed;
        }
    }
    component_detail::ReadFloat(in, "tween", tweenDurationSeconds);
    component_detail::ReadString(in, "normalSprite", normalSprite);
    component_detail::ReadString(in, "highlightedSprite", highlightedSprite);
    component_detail::ReadString(in, "pressedSprite", pressedSprite);
    component_detail::ReadString(in, "disabledSprite", disabledSprite);
    return true;
}

} // namespace gs::gui
