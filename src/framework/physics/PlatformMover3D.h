#pragma once

#include <string_view>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include "framework/Component.h"

namespace gs {

// ---- PlatformMover3D --------------------------------------------------------
// 3D 演示用往返平移 + 匀速自转组件（M9.6 动态平台验收用；纯数据驱动）：
// 只在播放态由 Scene::Update 调用 Update(owner, dt)，沿 axis 在出发点与
// 出发点 + axis * distance 间三角波往返（单程速度 speed m/s），同时绕 rotationAxis
// 以 rotationSpeed 度/秒自转。配合 kinematic Rigidbody3D + Collider3D 使用。
class PlatformMover3D final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return "PlatformMover3D";
    }

    glm::vec3 axis{1.0f, 0.0f, 0.0f};
    float distance = 2.0f; // 单程位移 m
    float speed = 1.0f;    // m/s
    glm::vec3 rotationAxis{0.0f, 1.0f, 0.0f};
    float rotationSpeed = 0.0f; // 度/秒

    void Update(Entity& owner, float deltaSeconds) override;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;

private:
    bool m_OriginValid = false;
    glm::vec3 m_Origin{0.0f, 0.0f, 0.0f};
    glm::quat m_OriginRotation{1.0f, 0.0f, 0.0f, 0.0f};
    float m_Elapsed = 0.0f;
};

} // namespace gs
