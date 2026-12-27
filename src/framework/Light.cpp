#include "framework/Light.h"

#include <algorithm>
#include <cmath>

#include "core/Log.h"
#include "framework/Components.h" // component_detail

namespace gs {

const char* Light::TypeNameOf(Type value) noexcept {
    switch (value) {
        case Type::Sun: return "sun";
        case Type::Point: return "point";
        case Type::Spot: return "spot";
    }
    return "point";
}

Light::Type Light::ParseType(std::string_view text) noexcept {
    if (text == "sun") {
        return Type::Sun;
    }
    if (text == "spot") {
        return Type::Spot;
    }
    return Type::Point;
}

void Light::ToJson(nlohmann::json& out) const {
    // "type" 是 SceneSerializer 的组件类型名（"Light"），光源类型用 "lightType" 避免覆盖。
    out["lightType"] = TypeNameOf(type);
    component_detail::WriteFloats(out, "color", &color.x, 3);
    out["intensity"] = intensity;
    out["range"] = range;
    out["spotInner"] = spotInner;
    out["spotOuter"] = spotOuter;
    out["castShadow"] = castShadow;
    out["importantBias"] = importantBias;
}

bool Light::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    // 缺字段/类型不符保留默认值（容错规则）；非有限值视为脏数据。
    if (const auto it = in.find("lightType"); it != in.end() && it->is_string()) {
        const std::string text = it->get<std::string>();
        if (text == "sun" || text == "point" || text == "spot") {
            type = ParseType(text);
        } else {
            GS_LOG_WARN("Light: 未识别的光源类型 '{}'，回落 point", text);
            type = Type::Point;
        }
    }
    float colorValues[3] = {color.r, color.g, color.b};
    if (component_detail::ReadFloats(in, "color", colorValues, 3)) {
        const glm::vec3 parsed{colorValues[0], colorValues[1], colorValues[2]};
        if (std::isfinite(parsed.x) && std::isfinite(parsed.y) && std::isfinite(parsed.z)) {
            color = parsed;
        }
    }
    float value = intensity;
    if (component_detail::ReadFloat(in, "intensity", value) && std::isfinite(value)) {
        intensity = std::max(0.0f, value);
    }
    value = range;
    if (component_detail::ReadFloat(in, "range", value) && std::isfinite(value)) {
        range = std::max(0.0001f, value);
    }
    value = spotInner;
    if (component_detail::ReadFloat(in, "spotInner", value) && std::isfinite(value)) {
        spotInner = std::clamp(value, 0.0f, 89.0f);
    }
    value = spotOuter;
    if (component_detail::ReadFloat(in, "spotOuter", value) && std::isfinite(value)) {
        spotOuter = std::clamp(value, 0.0f, 89.0f);
    }
    if (spotOuter < spotInner) {
        spotOuter = spotInner;
    }
    component_detail::ReadBool(in, "castShadow", castShadow);
    if (type == Type::Point) {
        castShadow = false; // 点光阴影本期不做（方案 §1.2 不做清单）
    }
    component_detail::ReadInt(in, "importantBias", importantBias);
    return true;
}

} // namespace gs
