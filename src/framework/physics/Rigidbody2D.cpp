#include "framework/physics/Rigidbody2D.h"

#include <cmath>
#include <string>

#include "core/Log.h"
#include "framework/Components.h"
#include "framework/physics/PhysicsComponentJson.h"

namespace gs {

const char* Rigidbody2D::TypeNameOf(Type value) noexcept {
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

bool Rigidbody2D::ParseType(std::string_view text, Type& out) noexcept {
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

void Rigidbody2D::ToJson(nlohmann::json& out) const {
    // 键名用 bodyType：组件序列化层的 "type" 已被组件类型名占用（如 "Rigidbody2D"）。
    out["bodyType"] = TypeNameOf(type);
    out["gravityScale"] = gravityScale;
    out["linearDamping"] = linearDamping;
    out["angularDamping"] = angularDamping;
    out["fixedRotation"] = fixedRotation;
    out["lockLinearX"] = lockLinearX;
    out["lockLinearY"] = lockLinearY;
    out["bullet"] = bullet;
    out["mass"] = mass;
}

bool Rigidbody2D::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        GS_LOG_WARN("Rigidbody2D: JSON 不是对象，拒绝加载");
        return false;
    }
    // 先取组件默认值：任一字段脏（类型错/非有限/越界）只保留该字段默认值并告警。
    Type newType = Type::Dynamic;
    float newGravityScale = 1.0f;
    float newLinearDamping = 0.0f;
    float newAngularDamping = 0.0f;
    bool newFixedRotation = false;
    bool newLockLinearX = false;
    bool newLockLinearY = false;
    bool newBullet = false;
    float newMass = 0.0f;

    const auto typeIt = in.find("bodyType");
    if (typeIt != in.end()) {
        if (!typeIt->is_string()) {
            physics_json::WarnInvalidField("Rigidbody2D", "bodyType");
        } else {
            const std::string text = typeIt->get<std::string>();
            Type parsed = Type::Dynamic;
            if (ParseType(text, parsed)) {
                newType = parsed;
            } else {
                GS_LOG_WARN("Rigidbody2D: 字段 'bodyType' 值 '{}' 未知，保留默认 '{}'", text,
                            TypeNameOf(newType));
            }
        }
    }
    physics_json::ReadFloatField(in, "Rigidbody2D", "gravityScale", newGravityScale);
    physics_json::ReadFloatChecked(
        in, "Rigidbody2D", "linearDamping", newLinearDamping,
        [](float value) { return std::isfinite(value) && value >= 0.0f; }, ">= 0");
    physics_json::ReadFloatChecked(
        in, "Rigidbody2D", "angularDamping", newAngularDamping,
        [](float value) { return std::isfinite(value) && value >= 0.0f; }, ">= 0");
    if (in.find("fixedRotation") != in.end()) {
        physics_json::ReadBoolField(in, "Rigidbody2D", "fixedRotation", newFixedRotation);
    } else if (in.find("freezeRotation") != in.end()) {
        physics_json::ReadBoolField(in, "Rigidbody2D", "freezeRotation", newFixedRotation);
    }
    physics_json::ReadBoolField(in, "Rigidbody2D", "lockLinearX", newLockLinearX);
    physics_json::ReadBoolField(in, "Rigidbody2D", "lockLinearY", newLockLinearY);
    physics_json::ReadBoolField(in, "Rigidbody2D", "bullet", newBullet);
    physics_json::ReadFloatChecked(
        in, "Rigidbody2D", "mass", newMass,
        [](float value) { return std::isfinite(value) && value >= 0.0f; }, ">= 0");

    type = newType;
    gravityScale = newGravityScale;
    linearDamping = newLinearDamping;
    angularDamping = newAngularDamping;
    fixedRotation = newFixedRotation;
    lockLinearX = newLockLinearX;
    lockLinearY = newLockLinearY;
    bullet = newBullet;
    mass = newMass;
    return true;
}

} // namespace gs
