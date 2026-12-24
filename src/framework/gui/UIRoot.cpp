#include "framework/gui/UIRoot.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "core/Log.h"
#include "framework/Components.h"

namespace gs::gui {
namespace {

// 未识别的 renderMode 值只告警一次（反复加载同一份脏存档/撤销重做时不刷屏）。
bool g_LoggedUnknownRenderMode = false;

} // namespace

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

const char* UIRootRenderModeToString(UIRootRenderMode mode) noexcept {
    switch (mode) {
    case UIRootRenderMode::WorldSpace:
        return "worldSpace";
    case UIRootRenderMode::ScreenSpaceCamera:
        return "screenSpaceCamera";
    case UIRootRenderMode::Overlay:
    default:
        return "overlay";
    }
}

bool ParseUIRootRenderMode(std::string_view text, UIRootRenderMode& out) noexcept {
    if (text == "overlay") {
        out = UIRootRenderMode::Overlay;
        return true;
    }
    if (text == "worldSpace") {
        out = UIRootRenderMode::WorldSpace;
        return true;
    }
    if (text == "screenSpaceCamera") {
        out = UIRootRenderMode::ScreenSpaceCamera;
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
    out["renderMode"] = UIRootRenderModeToString(renderMode);
    out["match"] = match;
    out["defaultTexture"] = defaultTexturePath;
    out["worldScale"] = worldScale;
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
    // renderMode：缺字段 = 旧存档，按默认 Overlay 读入不告警；
    // 存在但无法识别（如未来版本的 cameraSpace/worldSpace）→ 回落 Overlay + 告警一次（容错铁律 2）。
    if (const auto it = in.find("renderMode"); it != in.end()) {
        UIRootRenderMode parsed = renderMode;
        if (it->is_string() && ParseUIRootRenderMode(it->get<std::string>(), parsed)) {
            renderMode = parsed;
        } else if (!g_LoggedUnknownRenderMode) {
            g_LoggedUnknownRenderMode = true;
            GS_LOG_WARN("UIRoot: 未识别的 renderMode，已回落为 overlay（本期仅支持 overlay）");
        }
    }
    if (float matchValue = match; component_detail::ReadFloat(in, "match", matchValue)) {
        match = std::clamp(matchValue, 0.0f, 1.0f);
    }
    if (const auto it = in.find("defaultTexture"); it != in.end() && it->is_string()) {
        defaultTexturePath = it->get<std::string>();
    }
    if (float worldScaleValue = worldScale;
        component_detail::ReadFloat(in, "worldScale", worldScaleValue)) {
        worldScale = worldScaleValue > 0.0001f ? worldScaleValue : 0.0001f;
    }
    return true;
}

} // namespace gs::gui
