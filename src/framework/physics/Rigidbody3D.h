#pragma once

#include <string_view>

#include <nlohmann/json.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

// ---- Rigidbody3D ------------------------------------------------------------
// 3D 刚体属性（M9.3）：与 Collider3D 组合决定物理体类型与运动参数。
// 没有本组件时，带 Collider3D 的实体按 Static 刚体创建（静态障碍）。
// 仅在播放态由 PhysicsSystem3D 读取并同步到物理后端；编辑态只存数据。
class Rigidbody3D final : public Component {
public:
    enum class Type : u8 {
        Static,
        Dynamic,
        Kinematic,
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "Rigidbody3D"; }

    Type type = Type::Dynamic;
    float gravityScale = 1.0f;
    float linearDamping = 0.0f;
    float angularDamping = 0.0f;
    bool allowSleep = true;

    [[nodiscard]] static const char* TypeNameOf(Type value) noexcept;
    [[nodiscard]] static bool ParseType(std::string_view text, Type& out) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs
