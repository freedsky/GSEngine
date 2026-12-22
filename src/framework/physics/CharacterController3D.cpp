#include "framework/physics/CharacterController3D.h"

#include <algorithm>
#include <cmath>

#include "core/Log.h"
#include "framework/Components.h"
#include "framework/physics/PhysicsComponentJson.h"

namespace gs {

void CharacterController3D::Move(const glm::vec3& delta) noexcept {
    if (!std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z)) {
        return;
    }
    m_PendingMove.x += delta.x;
    m_PendingMove.z += delta.z;
}

bool CharacterController3D::ValidateParams(float radius, float height, float moveSpeed,
                                           float jumpHeight, float slopeLimit, float stepHeight,
                                           float skinWidth, float coyoteTime, float airControl,
                                           float mass, float friction) noexcept {
    if (!std::isfinite(radius) || !std::isfinite(height) || !std::isfinite(moveSpeed) ||
        !std::isfinite(jumpHeight) || !std::isfinite(slopeLimit) || !std::isfinite(stepHeight) ||
        !std::isfinite(skinWidth) || !std::isfinite(coyoteTime) || !std::isfinite(airControl) ||
        !std::isfinite(mass) || !std::isfinite(friction)) {
        return false;
    }
    if (!(radius > 0.0f) || !(height > 0.0f) || !(height >= 2.0f * radius) ||
        moveSpeed < 0.0f || jumpHeight < 0.0f || slopeLimit < 0.0f || !(slopeLimit < 90.0f) ||
        stepHeight < 0.0f || !(skinWidth > 0.0f) || coyoteTime < 0.0f || airControl < 0.0f ||
        airControl > 1.0f || !(mass > 0.0f) || friction < 0.0f) {
        return false;
    }
    return true;
}

bool CharacterController3D::ValidateParams() const noexcept {
    return ValidateParams(radius, height, moveSpeed, jumpHeight, slopeLimit, stepHeight,
                          skinWidth, coyoteTime, airControl, mass, friction);
}

void CharacterController3D::ToJson(nlohmann::json& out) const {
    out["radius"] = radius;
    out["height"] = height;
    out["moveSpeed"] = moveSpeed;
    out["jumpHeight"] = jumpHeight;
    out["slopeLimit"] = slopeLimit;
    out["stepHeight"] = stepHeight;
    out["skinWidth"] = skinWidth;
    out["coyoteTime"] = coyoteTime;
    out["airControl"] = airControl;
    out["mass"] = mass;
    out["friction"] = friction;
    out["enhancedSticking"] = enhancedSticking;
    out["layer"] = layer;
    out["mask"] = mask;
}

bool CharacterController3D::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        GS_LOG_WARN("CharacterController3D: JSON 不是对象，拒绝加载");
        return false;
    }
    float r = 0.3f;
    float h = 1.8f;
    float speed = 4.0f;
    float jump = 1.0f;
    float slope = 45.0f;
    float step = 0.3f;
    float skin = 0.02f;
    float coyote = 0.1f;
    float air = 0.75f;
    float newMass = 80.0f;
    float newFriction = 0.2f;
    bool newSticking = false;
    u32 newLayer = kDefaultLayer;
    u32 newMask = kDefaultMask;
    using physics_json::ReadFloatChecked;
    ReadFloatChecked(in, "CharacterController3D", "radius", r,
                     [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0");
    ReadFloatChecked(in, "CharacterController3D", "height", h,
                     [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0");
    ReadFloatChecked(in, "CharacterController3D", "moveSpeed", speed,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    ReadFloatChecked(in, "CharacterController3D", "jumpHeight", jump,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    ReadFloatChecked(in, "CharacterController3D", "slopeLimit", slope,
                     [](float v) { return std::isfinite(v) && v >= 0.0f && v < 90.0f; },
                     "[0, 90)");
    ReadFloatChecked(in, "CharacterController3D", "stepHeight", step,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    ReadFloatChecked(in, "CharacterController3D", "skinWidth", skin,
                     [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0");
    ReadFloatChecked(in, "CharacterController3D", "coyoteTime", coyote,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    ReadFloatChecked(in, "CharacterController3D", "airControl", air,
                     [](float v) { return std::isfinite(v) && v >= 0.0f && v <= 1.0f; },
                     "[0, 1]");
    ReadFloatChecked(in, "CharacterController3D", "mass", newMass,
                     [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0");
    ReadFloatChecked(in, "CharacterController3D", "friction", newFriction,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    physics_json::ReadBoolField(in, "CharacterController3D", "enhancedSticking", newSticking);
    physics_json::ReadU32Field(in, "CharacterController3D", "layer", newLayer);
    physics_json::ReadU32Field(in, "CharacterController3D", "mask", newMask);
    if (!(h >= 2.0f * r)) {
        GS_LOG_WARN("CharacterController3D: 参数约束失败（height={:.3f} < 2*radius={:.3f}），"
                    "radius/height 回退默认值",
                    h, 2.0f * r);
        r = 0.3f;
        h = 1.8f;
    }
    if (!ValidateParams(r, h, speed, jump, slope, step, skin, coyote, air, newMass,
                        newFriction)) {
        GS_LOG_WARN("CharacterController3D: 参数组合非法，回退默认参数");
        r = 0.3f;
        h = 1.8f;
        speed = 4.0f;
        jump = 1.0f;
        slope = 45.0f;
        step = 0.3f;
        skin = 0.02f;
        coyote = 0.1f;
        air = 0.75f;
        newMass = 80.0f;
        newFriction = 0.2f;
        newSticking = false;
        newLayer = kDefaultLayer;
        newMask = kDefaultMask;
    }
    radius = r;
    height = h;
    moveSpeed = speed;
    jumpHeight = jump;
    slopeLimit = slope;
    stepHeight = step;
    skinWidth = skin;
    coyoteTime = coyote;
    airControl = air;
    mass = newMass;
    friction = newFriction;
    enhancedSticking = newSticking;
    layer = newLayer;
    mask = newMask;
    return true;
}

} // namespace gs
