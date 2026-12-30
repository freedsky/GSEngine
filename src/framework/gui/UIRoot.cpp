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
bool g_LoggedInvalidPlaneDistance = false;

UIRootEntityRefCodec g_EntityRefCodec{};

u64 PackEntityId(EntityId id) noexcept {
    return (static_cast<u64>(id.index) << 32) | static_cast<u64>(id.generation);
}

EntityId UnpackEntityId(u64 raw) noexcept {
    return EntityId{static_cast<u32>(raw >> 32), static_cast<u32>(raw & 0xFFFFFFFFu)};
}

float SanitizePlaneDistance(float value, bool warn) {
    if (value > 0.0f && std::isfinite(value)) {
        return value;
    }
    if (warn && !g_LoggedInvalidPlaneDistance) {
        g_LoggedInvalidPlaneDistance = true;
        GS_LOG_WARN("UIRoot: planeDistance={} 非法（须 > 0 的有限值），已钳制为默认 5.0", value);
    }
    return 5.0f;
}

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

UIRootEntityRefCodec SetUIRootEntityRefCodec(const UIRootEntityRefCodec& codec) {
    const UIRootEntityRefCodec previous = g_EntityRefCodec;
    g_EntityRefCodec = codec;
    return previous;
}

void UIRoot::ToJson(nlohmann::json& out) const {
    const float referenceValues[2] = {referenceResolution.x, referenceResolution.y};
    component_detail::WriteFloats(out, "reference", referenceValues, 2);
    out["scaleMode"] = UIRootScaleModeToString(scaleMode);
    out["renderMode"] = UIRootRenderModeToString(renderMode);
    out["match"] = match;
    out["defaultTexture"] = defaultTexturePath;
    out["worldScale"] = worldScale;
    // E3：仅 ScreenSpaceCamera 输出新键（旧 Overlay/WorldSpace 输出逐字节不变）。
    if (renderMode == UIRootRenderMode::ScreenSpaceCamera) {
        u64 serial = 0;
        if (!targetCamera.IsNull()) {
            serial = (g_EntityRefCodec.encode != nullptr)
                         ? static_cast<u64>(g_EntityRefCodec.encode(targetCamera,
                                                                      g_EntityRefCodec.context))
                         : PackEntityId(targetCamera);
        }
        out["targetCamera"] = serial;
        out["planeDistance"] = SanitizePlaneDistance(planeDistance, /*warn=*/false);
    }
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
    // E3 字段：旧档缺字段 → 默认 (0, 5.0)。targetCamera 有编解码上下文时按存档序号解析，
    // 否则按内存原始句柄（打包 u64）还原（组件字段撤销快照路径）。
    targetCamera = EntityId{};
    if (const auto it = in.find("targetCamera"); it != in.end()) {
        u64 raw = 0;
        if (it->is_number_unsigned()) {
            raw = it->get<u64>();
        } else if (it->is_number_integer()) {
            const i64 signedRaw = it->get<i64>();
            raw = signedRaw > 0 ? static_cast<u64>(signedRaw) : 0;
        }
        if (raw > 0) {
            targetCamera = (g_EntityRefCodec.decode != nullptr)
                               ? g_EntityRefCodec.decode(static_cast<u32>(raw),
                                                         g_EntityRefCodec.context)
                               : UnpackEntityId(raw);
        }
    }
    planeDistance = 5.0f;
    if (const auto it = in.find("planeDistance"); it != in.end() && it->is_number()) {
        planeDistance = SanitizePlaneDistance(it->get<float>(), /*warn=*/true);
    }
    return true;
}

} // namespace gs::gui
