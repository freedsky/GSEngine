#include "framework/physics/PlatformMover3D.h"

#include <cmath>

#include <glm/gtc/quaternion.hpp>

#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/physics/PhysicsComponentJson.h"

namespace gs {

void PlatformMover3D::Update(Entity& owner, float deltaSeconds) {
    if (!m_OriginValid) {
        m_Origin = owner.transform.GetLocalPosition();
        m_OriginRotation = owner.transform.GetLocalQuat();
        m_OriginValid = true;
        m_Elapsed = 0.0f;
    }
    if (!std::isfinite(deltaSeconds) || deltaSeconds <= 0.0f) {
        return;
    }
    m_Elapsed += deltaSeconds;

    const bool translate = std::isfinite(speed) && speed > 0.0f && std::isfinite(distance) &&
                           distance > 0.0f;
    if (translate) {
        const float axisLength = glm::length(axis);
        if (std::isfinite(axisLength) && axisLength > 1.0e-6f) {
            const glm::vec3 direction = axis / axisLength;
            const float phase = m_Elapsed * speed / distance;
            float wrapped = std::fmod(phase, 2.0f);
            if (wrapped < 0.0f) {
                wrapped += 2.0f;
            }
            const float factor = wrapped <= 1.0f ? wrapped : 2.0f - wrapped;
            const glm::vec3 offset = direction * (distance * factor);
            owner.transform.SetLocalPosition(
                glm::vec3{m_Origin.x + offset.x, m_Origin.y + offset.y, m_Origin.z + offset.z});
        }
    }

    if (std::isfinite(rotationSpeed) && std::fabs(rotationSpeed) > 1.0e-6f) {
        const float axisLength = glm::length(rotationAxis);
        if (std::isfinite(axisLength) && axisLength > 1.0e-6f) {
            const glm::vec3 axisNormalized = rotationAxis / axisLength;
            const float degrees = m_Elapsed * rotationSpeed;
            const glm::quat spin =
                glm::angleAxis(glm::radians(degrees), axisNormalized);
            owner.transform.SetLocalRotation(glm::normalize(spin * m_OriginRotation));
        }
    }
}

void PlatformMover3D::ToJson(nlohmann::json& out) const {
    component_detail::WriteFloats(out, "axis", &axis.x, 3);
    out["distance"] = distance;
    out["speed"] = speed;
    component_detail::WriteFloats(out, "rotationAxis", &rotationAxis.x, 3);
    out["rotationSpeed"] = rotationSpeed;
}

bool PlatformMover3D::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        GS_LOG_WARN("PlatformMover3D: JSON 不是对象，拒绝加载");
        return false;
    }
    glm::vec3 newAxis{1.0f, 0.0f, 0.0f};
    float newDistance = 2.0f;
    float newSpeed = 1.0f;
    glm::vec3 newRotationAxis{0.0f, 1.0f, 0.0f};
    float newRotationSpeed = 0.0f;
    physics_json::ReadVec3Field(in, "PlatformMover3D", "axis", newAxis);
    physics_json::ReadFloatChecked(
        in, "PlatformMover3D", "distance", newDistance,
        [](float value) { return std::isfinite(value) && value > 0.0f; }, "> 0");
    physics_json::ReadFloatChecked(
        in, "PlatformMover3D", "speed", newSpeed,
        [](float value) { return std::isfinite(value) && value > 0.0f; }, "> 0");
    physics_json::ReadVec3Field(in, "PlatformMover3D", "rotationAxis", newRotationAxis);
    physics_json::ReadFloatField(in, "PlatformMover3D", "rotationSpeed", newRotationSpeed);
    axis = newAxis;
    distance = newDistance;
    speed = newSpeed;
    rotationAxis = newRotationAxis;
    rotationSpeed = newRotationSpeed;
    m_OriginValid = false;
    m_Elapsed = 0.0f;
    return true;
}

} // namespace gs
