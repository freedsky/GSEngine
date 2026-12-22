#include "framework/physics/Rigidbody3D.h"

#include <cmath>
#include <string>

#include "core/Log.h"
#include "framework/Components.h"
#include "framework/physics/PhysicsComponentJson.h"

namespace gs {

const char* Rigidbody3D::TypeNameOf(Type value) noexcept {
    switch (value) {
        case Type::Static:
            return "static";
        case Type::Dynamic:
            return "dynamic";
        case Type::Kinematic:
            return "kinematic";
    }
    return "dynamic";
}

bool Rigidbody3D::ParseType(std::string_view text, Type& out) noexcept {
    if (text == "static") {
        out = Type::Static;
        return true;
    }
    if (text == "dynamic") {
        out = Type::Dynamic;
        return true;
    }
    if (text == "kinematic") {
        out = Type::Kinematic;
        return true;
    }
    return false;
}

void Rigidbody3D::ToJson(nlohmann::json& out) const {
    // 键名用 bodyType：组件序列化层的 "type" 已被组件类型名占用。
    out["bodyType"] = TypeNameOf(type);
    out["gravityScale"] = gravityScale;
    out["linearDamping"] = linearDamping;
    out["angularDamping"] = angularDamping;
    out["allowSleep"] = allowSleep;
}

bool Rigidbody3D::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        GS_LOG_WARN("Rigidbody3D: JSON 不是对象，拒绝加载");
        return false;
    }
    Type newType = Type::Dynamic;
    float newGravityScale = 1.0f;
    float newLinearDamping = 0.0f;
    float newAngularDamping = 0.0f;
    bool newAllowSleep = true;

    const auto typeIt = in.find("bodyType");
    if (typeIt != in.end()) {
        if (!typeIt->is_string()) {
            physics_json::WarnInvalidField("Rigidbody3D", "bodyType");
        } else {
            const std::string text = typeIt->get<std::string>();
            Type parsed = Type::Dynamic;
            if (ParseType(text, parsed)) {
                newType = parsed;
            } else {
                GS_LOG_WARN("Rigidbody3D: 字段 'bodyType' 值 '{}' 未知，保留默认 '{}'", text,
                            TypeNameOf(newType));
            }
        }
    }
    physics_json::ReadFloatField(in, "Rigidbody3D", "gravityScale", newGravityScale);
    physics_json::ReadFloatChecked(
        in, "Rigidbody3D", "linearDamping", newLinearDamping,
        [](float value) { return std::isfinite(value) && value >= 0.0f; }, ">= 0");
    physics_json::ReadFloatChecked(
        in, "Rigidbody3D", "angularDamping", newAngularDamping,
        [](float value) { return std::isfinite(value) && value >= 0.0f; }, ">= 0");
    physics_json::ReadBoolField(in, "Rigidbody3D", "allowSleep", newAllowSleep);

    type = newType;
    gravityScale = newGravityScale;
    linearDamping = newLinearDamping;
    angularDamping = newAngularDamping;
    allowSleep = newAllowSleep;
    return true;
}

} // namespace gs
