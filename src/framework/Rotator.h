#pragma once

#include <string_view>

#include <nlohmann/json.hpp>

#include "framework/Component.h"

namespace gs {

// ---- Rotator ----------------------------------------------------------------
// 绕本地 Z 轴的匀速旋转动画组件（M8.4 demo_mixed 的「旋转精灵」用；纯数据驱动）。
//
// 语义：每帧由 Scene::Update 调用 Update(owner, dt)，按角速度把 delta 绕本地 +Z
// 后乘到所属实体的本地旋转四元数上——保留实体已有旋转（含 3D 欧拉角），在其上叠加自转。
// 正值 = 屏幕顺时针（与 Transform::SetLocalRotation(float) 同一约定，y 向下坐标系）。
//
// 与 Animator 的分工：Animator 管逐帧换 UV 的帧动画；Rotator 管 Transform 旋转。
// 只在播放态由 Scene::Update 驱动（编辑态只刷新世界矩阵，不会自己转起来）。
class Rotator final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "Rotator"; }

    // 角速度（度/秒）。0 / 非有限值不旋转（Update 里忽略，避免把 NaN 写进四元数）。
    float degreesPerSecond = 90.0f;

    void Update(Entity& owner, float deltaSeconds) override;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs
