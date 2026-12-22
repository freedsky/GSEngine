#include "framework/physics/PlatformMover2D.h"

#include <cmath>

#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/physics/PhysicsComponentJson.h"

namespace gs {

void PlatformMover2D::Update(Entity& owner, float deltaSeconds) {
    if (!m_OriginValid) {
        m_Origin = owner.transform.GetLocalPosition();
        m_OriginValid = true;
        m_Elapsed = 0.0f;
    }
    if (!std::isfinite(deltaSeconds) || deltaSeconds <= 0.0f ||
        !std::isfinite(speed) || speed <= 0.0f || !std::isfinite(distance) ||
        !(distance > 0.0f)) {
        return;
    }
    const float axisLength = glm::length(axis);
    if (!std::isfinite(axisLength) || !(axisLength > 1.0e-6f)) {
        return;
    }
    const glm::vec2 direction = axis / axisLength;
    m_Elapsed += deltaSeconds;
    const float phase = m_Elapsed * speed / distance; // 每 2 单位完成一次往返
    float wrapped = std::fmod(phase, 2.0f);
    if (wrapped < 0.0f) {
        wrapped += 2.0f;
    }
    const float factor = wrapped <= 1.0f ? wrapped : 2.0f - wrapped;
    const glm::vec2 offset = direction * (distance * factor);
    owner.transform.SetLocalPosition(
        glm::vec3{m_Origin.x + offset.x, m_Origin.y + offset.y, m_Origin.z});
}

void PlatformMover2D::ToJson(nlohmann::json& out) const {
    out["axis"] = nlohmann::json::array({axis.x, axis.y});
    out["distance"] = distance;
    out["speed"] = speed;
}

bool PlatformMover2D::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        GS_LOG_WARN("PlatformMover2D: JSON 不是对象，拒绝加载");
        return false;
    }
    glm::vec2 newAxis{1.0f, 0.0f};
    float newDistance = 120.0f;
    float newSpeed = 60.0f;
    physics_json::ReadVec2Field(in, "PlatformMover2D", "axis", newAxis);
    physics_json::ReadFloatChecked(
        in, "PlatformMover2D", "distance", newDistance,
        [](float value) { return std::isfinite(value) && value > 0.0f; }, "> 0");
    physics_json::ReadFloatChecked(
        in, "PlatformMover2D", "speed", newSpeed,
        [](float value) { return std::isfinite(value) && value > 0.0f; }, "> 0");
    axis = newAxis;
    distance = newDistance;
    speed = newSpeed;
    m_OriginValid = false;
    m_Elapsed = 0.0f;
    return true;
}

} // namespace gs
