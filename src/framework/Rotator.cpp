#include "framework/Rotator.h"

#include <cmath>

#include <glm/gtc/quaternion.hpp>

#include "framework/Components.h" // component_detail 读写辅助
#include "framework/Entity.h"

namespace gs {

void Rotator::Update(Entity& owner, float deltaSeconds) {
    if (!std::isfinite(degreesPerSecond) || degreesPerSecond == 0.0f ||
        !std::isfinite(deltaSeconds) || deltaSeconds <= 0.0f) {
        return;
    }
    const float radians = glm::radians(degreesPerSecond) * deltaSeconds;
    // 绕本地 +Z 轴后乘：q' = q * Rz(Δ)。对纯 z 旋转的实体，结果等价于 GetLocalRotation() + Δ
    // （WorldRotation 同向递增）；对带欧拉 x/y 的 3D 实体只叠加本地自转，不破坏原有姿态。
    const glm::quat spin = glm::angleAxis(radians, glm::vec3{0.0f, 0.0f, 1.0f});
    owner.transform.SetLocalRotation(owner.transform.GetLocalQuat() * spin);
}

void Rotator::ToJson(nlohmann::json& out) const {
    out["degreesPerSecond"] = degreesPerSecond;
}

bool Rotator::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    // 缺字段/类型不符保留默认值（容错规则）；非有限值视为脏数据，保留默认角速度。
    float speed = degreesPerSecond;
    if (component_detail::ReadFloat(in, "degreesPerSecond", speed) && std::isfinite(speed)) {
        degreesPerSecond = speed;
    }
    return true;
}

} // namespace gs
