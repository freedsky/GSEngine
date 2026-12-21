#include "framework/gui/UIRoot.h"

#include <algorithm>
#include <cmath>

#include "framework/Components.h"

namespace gs::gui {

const char* UIRootScaleModeToString(UIRootScaleMode mode) noexcept {
    switch (mode) {
    case UIRootScaleMode::MatchWidthOrHeight:
        return "matchWidthOrHeight";
    case UIRootScaleMode::ConstantPixel:
    default:
        return "constantPixel";
    }
}

bool ParseUIRootScaleMode(std::string_view text, UIRootScaleMode& out) noexcept {
    if (text == "constantPixel") {
        out = UIRootScaleMode::ConstantPixel;
        return true;
    }
    if (text == "matchWidthOrHeight" || text == "match") {
        out = UIRootScaleMode::MatchWidthOrHeight;
        return true;
    }
    return false;
}

float UIRoot::ResolveScale(Extent2D viewport) const {
    if (viewport.IsEmpty()) {
        return 1.0f;
    }
    switch (scaleMode) {
    case UIRootScaleMode::MatchWidthOrHeight: {
        if (referenceResolution.x <= 0.0f || referenceResolution.y <= 0.0f) {
            return 1.0f;
        }
        const float logWidth = std::log2(static_cast<float>(viewport.width) / referenceResolution.x);
        const float logHeight =
            std::log2(static_cast<float>(viewport.height) / referenceResolution.y);
        const float weight = std::clamp(match, 0.0f, 1.0f);
        const float scale = std::pow(2.0f, logWidth + (logHeight - logWidth) * weight);
        return (std::isfinite(scale) && scale > 0.0f) ? scale : 1.0f;
    }
    case UIRootScaleMode::ConstantPixel:
    default:
        return 1.0f;
    }
}

Rect UIRoot::ResolveCanvasRect(Extent2D viewport) const {
    if (viewport.IsEmpty()) {
        return Rect{};
    }
    const float scale = ResolveScale(viewport);
    return Rect{0.0f, 0.0f, static_cast<float>(viewport.width) / scale,
                static_cast<float>(viewport.height) / scale};
}

void UIRoot::ToJson(nlohmann::json& out) const {
    const float referenceValues[2] = {referenceResolution.x, referenceResolution.y};
    component_detail::WriteFloats(out, "reference", referenceValues, 2);
    out["scaleMode"] = UIRootScaleModeToString(scaleMode);
    out["match"] = match;
    out["defaultTexture"] = defaultTexturePath;
}

bool UIRoot::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    float referenceValues[2] = {referenceResolution.x, referenceResolution.y};
    if (component_detail::ReadFloats(in, "reference", referenceValues, 2)) {
        referenceResolution = glm::vec2{referenceValues[0], referenceValues[1]};
    }
    if (const auto it = in.find("scaleMode"); it != in.end() && it->is_string()) {
        UIRootScaleMode parsed = scaleMode;
        if (ParseUIRootScaleMode(it->get<std::string>(), parsed)) {
            scaleMode = parsed;
        }
    }
    if (float matchValue = match; component_detail::ReadFloat(in, "match", matchValue)) {
        match = std::clamp(matchValue, 0.0f, 1.0f);
    }
    if (const auto it = in.find("defaultTexture"); it != in.end() && it->is_string()) {
        defaultTexturePath = it->get<std::string>();
    }
    return true;
}

} // namespace gs::gui
