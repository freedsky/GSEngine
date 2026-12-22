#pragma once

#include <string_view>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "framework/Component.h"

namespace gs {

// ---- PlatformMover2D --------------------------------------------------------
// 2D 演示用匀速往返移动组件（M9.5 动态平台验收用；纯数据驱动）：
// 只在播放态由 Scene::Update 调用 Update(owner, dt)，沿 axis 方向在出发点与
// 出发点 + axis * distance 之间做三角波往返（单程速度 speed px/s）。
// 配合 kinematic Rigidbody2D + 静态 Collider2D 使用；模拟层负责把 Transform 变化
// 同步回物理体。
class PlatformMover2D final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return "PlatformMover2D";
    }

    glm::vec2 axis{1.0f, 0.0f};
    float distance = 120.0f; // 单程位移 px
    float speed = 60.0f;     // px/s

    void Update(Entity& owner, float deltaSeconds) override;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;

private:
    bool m_OriginValid = false;
    glm::vec3 m_Origin{0.0f, 0.0f, 0.0f};
    float m_Elapsed = 0.0f;
};

} // namespace gs
