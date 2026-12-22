#pragma once

#include <string_view>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

// ---- CharacterController2D --------------------------------------------------
// 2D 角色控制器（M9.5，方案 §4.7 算法组件）：动态胶囊体（零摩擦/锁旋转/bullet）
// + 地面/台阶探测（只走 IPhysicsWorld2D 公开的 Raycast/Overlap，不扩接口）。
//
// 玩法层通过 SetMoveInput()/Jump() 写入意图；实际推进由 PhysicsSystem2D 在每个
// 固定步内完成（保证 30/60fps 轨迹一致），结果在 PostStep 写回 Transform。
// 与 Rigidbody2D/Collider2D 互斥（PhysicsSystem2D 发现时告警并拒绝建角色体）。
class CharacterController2D final : public Component {
public:
    // 角色专属 layer 位（bit 30）：查询 mask 会剔除该位，避免射线命中自身胶囊。
    static constexpr u32 kDefaultLayer = 0x40000000u;
    static constexpr u32 kDefaultMask = 0xFFFFFFFFu;

    struct ProbeDebug {
        bool active = false;
        glm::vec2 from{0.0f, 0.0f};
        glm::vec2 to{0.0f, 0.0f};
        bool hit = false;
        glm::vec2 point{0.0f, 0.0f};
        glm::vec2 normal{0.0f, 0.0f};
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return "CharacterController2D";
    }

    // 胶囊：radius 像素；height 为总高（含两端半球，像素）
    float radius = 12.0f;
    float height = 48.0f;

    // 运动参数（全部序列化；探测容差随参数推导，不硬编码魔数）
    float moveSpeed = 180.0f;     // 水平速度 px/s
    float jumpHeight = 64.0f;     // 跳跃高度 px
    float maxSlopeAngle = 45.0f;  // 可站立/行走的最大坡角（度）
    float stepHeight = 12.0f;     // 可自动抬脚的最大台阶高度 px
    float skinWidth = 2.0f;       // 地面探测容差 px
    float coyoteTime = 0.1f;      // 离地后仍允许跳跃的宽限秒数
    float airControl = 0.75f;     // 空中水平速度系数 0..1

    // 碰撞过滤（角色本体）：默认独占 bit30
    u32 layer = kDefaultLayer;
    u32 mask = kDefaultMask;

    // ---- 输入（玩法层写入）----
    void SetMoveInput(float horizontal) noexcept;
    [[nodiscard]] float MoveInput() const noexcept { return m_MoveInput; }
    void Jump() noexcept { m_JumpRequested = true; }
    [[nodiscard]] bool JumpRequested() const noexcept { return m_JumpRequested; }
    void ClearJumpRequest() noexcept { m_JumpRequested = false; }

    // ---- 运行时只读状态（PhysicsSystem2D 固定步写入，不序列化）----
    [[nodiscard]] bool IsGrounded() const noexcept { return m_Grounded; }
    [[nodiscard]] bool IsOnSteepSlope() const noexcept { return m_OnSteep; }
    [[nodiscard]] bool HasGroundContact() const noexcept { return m_Contact; }
    [[nodiscard]] glm::vec2 GroundNormal() const noexcept { return m_GroundNormal; }
    [[nodiscard]] glm::vec2 LinearVelocity() const noexcept { return m_Velocity; }
    [[nodiscard]] float CoyoteTimer() const noexcept { return m_CoyoteTimer; }
    [[nodiscard]] const ProbeDebug& GroundProbe() const noexcept { return m_GroundProbe; }
    [[nodiscard]] const ProbeDebug& StepProbe() const noexcept { return m_StepProbe; }

    // 参数合法性（序列化加载与运行期对账共用）
    [[nodiscard]] bool ValidateParams() const noexcept;
    [[nodiscard]] static bool ValidateParams(float radius, float height, float moveSpeed,
                                             float jumpHeight, float maxSlopeAngle,
                                             float stepHeight, float skinWidth,
                                             float coyoteTime, float airControl) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;

private:
    friend class PhysicsSystem2D;

    float m_MoveInput = 0.0f;
    bool m_JumpRequested = false;

    bool m_Grounded = false;
    bool m_OnSteep = false;
    bool m_Contact = false;
    glm::vec2 m_GroundNormal{0.0f, -1.0f};
    glm::vec2 m_Velocity{0.0f, 0.0f};
    float m_CoyoteTimer = 0.0f;
    ProbeDebug m_GroundProbe;
    ProbeDebug m_StepProbe;
};

} // namespace gs
