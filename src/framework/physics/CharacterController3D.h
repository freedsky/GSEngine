#pragma once

#include <string_view>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "core/Types.h"
#include "framework/Component.h"
#include "physics/CharacterBridge3D.h"

namespace gs {

// ---- CharacterController3D --------------------------------------------------
// 3D 角色控制器（M9.6，方案 §4.7）：Jolt Character 胶囊 + 固定步运动/台阶/坡面处理。
// 游戏层调用 Move()/Jump() 写意图；推进由 PhysicsSystem3D::Step 在每个固定步内完成
// （保证 30/60fps 轨迹一致），结果在 PostStep 写回 Transform。
// 与 Rigidbody3D/Collider3D 互斥（发现时告警并拒绝创建角色体）。
class CharacterController3D final : public Component {
public:
    // 角色专属 layer 位（bit 30）：查询/地面复核会剔除该位，避免命中自身胶囊。
    static constexpr u32 kDefaultLayer = 0x40000000u;
    static constexpr u32 kDefaultMask = 0xFFFFFFFFu;

    struct ProbeDebug {
        bool active = false;
        glm::vec3 from{0.0f, 0.0f, 0.0f};
        glm::vec3 to{0.0f, 0.0f, 0.0f};
        bool hit = false;
        glm::vec3 point{0.0f, 0.0f, 0.0f};
        glm::vec3 normal{0.0f, 0.0f, 0.0f};
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return "CharacterController3D";
    }

    // 胶囊：radius 米；height 为总高（含两端半球，米；须 >= 2*radius）
    float radius = 0.3f;
    float height = 1.8f;

    // 运动参数（全部序列化；探测容差随参数推导）
    float moveSpeed = 4.0f;      // 水平速度 m/s
    float jumpHeight = 1.0f;     // 跳跃高度 m
    float slopeLimit = 45.0f;    // 可站立/行走的最大坡角（度）
    float stepHeight = 0.3f;     // 可自动抬脚的最大台阶高度 m
    float skinWidth = 0.02f;     // 地面探测容差 m
    float coyoteTime = 0.1f;     // 离地后仍允许跳跃的宽限秒数
    float airControl = 0.75f;    // 空中水平速度系数 0..1
    float mass = 80.0f;
    float friction = 0.2f;
    bool enhancedSticking = false;

    // 碰撞过滤（角色本体）：默认独占 bit30
    u32 layer = kDefaultLayer;
    u32 mask = kDefaultMask;

    // ---- 输入（玩法层写入）----
    // 帧内水平位移意图（米），仅使用 x/z 分量；由固定步按步长消耗。
    void Move(const glm::vec3& delta) noexcept;
    void ClearPendingMove() noexcept { m_PendingMove = glm::vec3{0.0f, 0.0f, 0.0f}; }
    [[nodiscard]] glm::vec3 PendingMove() const noexcept { return m_PendingMove; }
    void Jump() noexcept { m_JumpRequested = true; }
    [[nodiscard]] bool JumpRequested() const noexcept { return m_JumpRequested; }
    void ClearJumpRequest() noexcept { m_JumpRequested = false; }

    // ---- 运行时只读状态（PhysicsSystem3D 固定步写入，不序列化）----
    [[nodiscard]] bool IsGrounded() const noexcept { return m_Grounded; }
    [[nodiscard]] bool IsOnSteepSlope() const noexcept { return m_OnSteep; }
    [[nodiscard]] bool HasGroundContact() const noexcept { return m_Contact; }
    [[nodiscard]] CharacterGroundState3D GroundState() const noexcept { return m_GroundState; }
    [[nodiscard]] glm::vec3 GroundNormal() const noexcept { return m_GroundNormal; }
    [[nodiscard]] glm::vec3 GroundPosition() const noexcept { return m_GroundPosition; }
    [[nodiscard]] glm::vec3 LinearVelocity() const noexcept { return m_Velocity; }
    [[nodiscard]] glm::vec3 GroundVelocity() const noexcept { return m_GroundVelocity; }
    [[nodiscard]] glm::vec3 PlatformDelta() const noexcept { return m_PlatformDelta; }
    [[nodiscard]] BodyHandle GroundBody() const noexcept { return m_GroundBody; }
    [[nodiscard]] float CoyoteTimer() const noexcept { return m_CoyoteTimer; }
    [[nodiscard]] const ProbeDebug& GroundProbe() const noexcept { return m_GroundProbe; }
    [[nodiscard]] const ProbeDebug& StepProbe() const noexcept { return m_StepProbe; }

    // 参数合法性（序列化加载与运行期对账共用）
    [[nodiscard]] bool ValidateParams() const noexcept;
    [[nodiscard]] static bool ValidateParams(float radius, float height, float moveSpeed,
                                             float jumpHeight, float slopeLimit, float stepHeight,
                                             float skinWidth, float coyoteTime, float airControl,
                                             float mass, float friction) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;

private:
    friend class PhysicsSystem3D;

    glm::vec3 m_PendingMove{0.0f, 0.0f, 0.0f};
    bool m_JumpRequested = false;

    bool m_Grounded = false;
    bool m_OnSteep = false;
    bool m_Contact = false;
    CharacterGroundState3D m_GroundState = CharacterGroundState3D::InAir;
    glm::vec3 m_GroundNormal{0.0f, 1.0f, 0.0f};
    glm::vec3 m_GroundPosition{0.0f, 0.0f, 0.0f};
    glm::vec3 m_Velocity{0.0f, 0.0f, 0.0f};
    glm::vec3 m_GroundVelocity{0.0f, 0.0f, 0.0f};
    glm::vec3 m_PlatformDelta{0.0f, 0.0f, 0.0f};
    BodyHandle m_GroundBody{};
    float m_CoyoteTimer = 0.0f;
    ProbeDebug m_GroundProbe;
    ProbeDebug m_StepProbe;
};

} // namespace gs
