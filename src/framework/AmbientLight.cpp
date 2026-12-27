#include "framework/AmbientLight.h"

#include <algorithm>
#include <cmath>

#include "core/Log.h"
#include "framework/Components.h" // component_detail

namespace gs {

const char* AmbientLight::FogModeName(FogMode mode) noexcept {
    switch (mode) {
        case FogMode::None: return "none";
        case FogMode::Linear: return "linear";
        case FogMode::Exponential: return "exponential";
    }
    return "none";
}

AmbientLight::FogMode AmbientLight::ParseFogMode(std::string_view text) noexcept {
    if (text == "linear") {
        return FogMode::Linear;
    }
    if (text == "exponential") {
        return FogMode::Exponential;
    }
    return FogMode::None;
}

namespace {

bool ReadFiniteVec3(const nlohmann::json& in, const char* key, glm::vec3& out) {
    float values[3] = {out.x, out.y, out.z};
    if (!component_detail::ReadFloats(in, key, values, 3)) {
        return false;
    }
    const glm::vec3 parsed{values[0], values[1], values[2]};
    if (!std::isfinite(parsed.x) || !std::isfinite(parsed.y) || !std::isfinite(parsed.z)) {
        return false;
    }
    out = parsed;
    return true;
}

bool ReadFiniteFloat(const nlohmann::json& in, const char* key, float& out) {
    float value = out;
    if (!component_detail::ReadFloat(in, key, value) || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

} // namespace

void AmbientLight::ToJson(nlohmann::json& out) const {
    component_detail::WriteFloats(out, "skyZenith", &skyZenith.x, 3);
    component_detail::WriteFloats(out, "skyEquator", &skyEquator.x, 3);
    component_detail::WriteFloats(out, "skyGround", &skyGround.x, 3);
    out["skyIntensity"] = skyIntensity;

    out["fogMode"] = FogModeName(fogMode);
    component_detail::WriteFloats(out, "fogColor", &fogColor.x, 3);
    out["fogStart"] = fogStart;
    out["fogEnd"] = fogEnd;
    out["fogDensity"] = fogDensity;
    out["exposure"] = exposure;
}

bool AmbientLight::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    ReadFiniteVec3(in, "skyZenith", skyZenith);
    ReadFiniteVec3(in, "skyEquator", skyEquator);
    ReadFiniteVec3(in, "skyGround", skyGround);
    if (ReadFiniteFloat(in, "skyIntensity", skyIntensity)) {
        skyIntensity = std::max(0.0f, skyIntensity);
    }

    if (const auto it = in.find("fogMode"); it != in.end() && it->is_string()) {
        const std::string text = it->get<std::string>();
        if (text == "none" || text == "linear" || text == "exponential") {
            fogMode = ParseFogMode(text);
        } else {
            GS_LOG_WARN("AmbientLight: 未识别的雾模式 '{}'，回落 none", text);
            fogMode = FogMode::None;
        }
    }
    ReadFiniteVec3(in, "fogColor", fogColor);
    ReadFiniteFloat(in, "fogStart", fogStart);
    ReadFiniteFloat(in, "fogEnd", fogEnd);
    ReadFiniteFloat(in, "fogDensity", fogDensity);
    fogStart = std::max(0.0f, fogStart);
    fogEnd = std::max(fogStart + 0.0001f, fogEnd);
    fogDensity = std::max(0.0f, fogDensity);
    if (ReadFiniteFloat(in, "exposure", exposure)) {
        exposure = std::clamp(exposure, 0.01f, 16.0f);
    }
    return true;
}

} // namespace gs
