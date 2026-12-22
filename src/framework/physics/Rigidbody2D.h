#pragma once

#include <string_view>

#include <nlohmann/json.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

// ---- Rigidbody2D ------------------------------------------------------------
// 2D 刚体属性（M9.1）：与 Collider2D 组合决定物理体类型与运动参数。
// 没有本组件时，带 Collider2D 的实体按 Static 刚体创建（静态障碍）。
// 仅在播放态由 PhysicsSystem2D 读取并同步到物理后端；编辑态只存数据。
class Rigidbody2D final : public Component {
public:
    enum class Type : u8 {
        Static,
        Dynamic,
        Kinematic,
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "Rigidbody2D"; }

    Type type = Type::Dynamic;
    float gravityScale = 1.0f;
    float linearDamping = 0.0f;
    float angularDamping = 0.0f;
    bool fixedRotation = false;
    bool lockLinearX = false;
    bool lockLinearY = false;
    bool bullet = false;
    // 显式质量覆盖（kg）；<=0 由 Collider2D.density 自动计算
    float mass = 0.0f;

    [[nodiscard]] static const char* TypeNameOf(Type value) noexcept;
    [[nodiscard]] static bool ParseType(std::string_view text, Type& out) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs
