#include "framework/physics/CharacterController2D.h"

#include <algorithm>
#include <cmath>

#include "core/Log.h"
#include "framework/physics/PhysicsComponentJson.h"

namespace gs {

void CharacterController2D::SetMoveInput(float horizontal) noexcept {
    if (!std::isfinite(horizontal)) {
        m_MoveInput = 0.0f;
        return;
    }
    m_MoveInput = std::clamp(horizontal, -1.0f, 1.0f);
}

bool CharacterController2D::ValidateParams(float radius, float height, float moveSpeed,
                                           float jumpHeight, float maxSlopeAngle,
                                           float stepHeight, float skinWidth,
                                           float coyoteTime, float airControl) noexcept {
    if (!std::isfinite(radius) || !std::isfinite(height) || !std::isfinite(moveSpeed) ||
        !std::isfinite(jumpHeight) || !std::isfinite(maxSlopeAngle) ||
        !std::isfinite(stepHeight) || !std::isfinite(skinWidth) ||
        !std::isfinite(coyoteTime) || !std::isfinite(airControl)) {
        return false;
    }
    if (!(radius > 0.0f) || !(height > 0.0f) || moveSpeed < 0.0f || jumpHeight < 0.0f ||
        maxSlopeAngle < 0.0f || !(maxSlopeAngle < 90.0f) || stepHeight < 0.0f ||
        !(skinWidth > 0.0f) || coyoteTime < 0.0f || airControl < 0.0f || airControl > 1.0f) {
        return false;
    }
    return true;
}

bool CharacterController2D::ValidateParams() const noexcept {
    return ValidateParams(radius, height, moveSpeed, jumpHeight, maxSlopeAngle, stepHeight,
                          skinWidth, coyoteTime, airControl);
}

void CharacterController2D::ToJson(nlohmann::json& out) const {
    out["radius"] = radius;
    out["height"] = height;
    out["moveSpeed"] = moveSpeed;
    out["jumpHeight"] = jumpHeight;
    out["maxSlopeAngle"] = maxSlopeAngle;
    out["stepHeight"] = stepHeight;
    out["skinWidth"] = skinWidth;
    out["coyoteTime"] = coyoteTime;
    out["airControl"] = airControl;
    out["layer"] = layer;
    out["mask"] = mask;
}

bool CharacterController2D::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        GS_LOG_WARN("CharacterController2D: JSON 不是对象，拒绝加载");
        return false;
    }
    float r = 12.0f;
    float h = 48.0f;
    float speed = 180.0f;
    float jump = 64.0f;
    float slope = 45.0f;
    float step = 12.0f;
    float skin = 2.0f;
    float coyote = 0.1f;
    float air = 0.75f;
    u32 newLayer = kDefaultLayer;
    u32 newMask = kDefaultMask;
    using physics_json::ReadFloatChecked;
    ReadFloatChecked(in, "CharacterController2D", "radius", r,
                     [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0");
    ReadFloatChecked(in, "CharacterController2D", "height", h,
                     [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0");
    ReadFloatChecked(in, "CharacterController2D", "moveSpeed", speed,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    ReadFloatChecked(in, "CharacterController2D", "jumpHeight", jump,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    ReadFloatChecked(in, "CharacterController2D", "maxSlopeAngle", slope,
                     [](float v) { return std::isfinite(v) && v >= 0.0f && v < 90.0f; },
                     "[0, 90)");
    ReadFloatChecked(in, "CharacterController2D", "stepHeight", step,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    ReadFloatChecked(in, "CharacterController2D", "skinWidth", skin,
                     [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0");
    ReadFloatChecked(in, "CharacterController2D", "coyoteTime", coyote,
                     [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0");
    ReadFloatChecked(in, "CharacterController2D", "airControl", air,
                     [](float v) { return std::isfinite(v) && v >= 0.0f && v <= 1.0f; },
                     "[0, 1]");
    physics_json::ReadU32Field(in, "CharacterController2D", "layer", newLayer);
    physics_json::ReadU32Field(in, "CharacterController2D", "mask", newMask);
    if (!ValidateParams(r, h, speed, jump, slope, step, skin, coyote, air)) {
        GS_LOG_WARN("CharacterController2D: 参数组合非法，回退默认参数");
        r = 12.0f;
        h = 48.0f;
        speed = 180.0f;
        jump = 64.0f;
        slope = 45.0f;
        step = 12.0f;
        skin = 2.0f;
        coyote = 0.1f;
        air = 0.75f;
        newLayer = kDefaultLayer;
        newMask = kDefaultMask;
    }
    radius = r;
    height = h;
    moveSpeed = speed;
    jumpHeight = jump;
    maxSlopeAngle = slope;
    stepHeight = step;
    skinWidth = skin;
    coyoteTime = coyote;
    airControl = air;
    layer = newLayer;
    mask = newMask;
    return true;
}

} // namespace gs
