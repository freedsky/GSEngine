#pragma once

// ---- CharacterBridge3D ------------------------------------------------------
// 3D 角色控制器后端桥接抽象（M9.6，方案 §4.7/§M9.6）。
// 角色控制器的移动/台阶探测由 PhysicsSystem3D 在固定步内驱动，后端只需提供
// 角色体创建/销毁、速度/位姿读写、PostSimulation 结果与角色胶囊查询。
// 不改动 IPhysicsWorld3D（保持世界接口精简），Jolt 类型不外泄到本头。

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "core/Types.h"
#include "physics/PhysicsTypes.h"

namespace gs {

using CharacterHandle3D = Handle;

enum class CharacterGroundState3D : u8 {
    OnGround,
    OnSteepGround,
    NotSupported,
    InAir,
};

struct CharacterDesc3D {
    glm::vec3 position{0.0f, 0.0f, 0.0f}; // 胶囊几何中心（引擎 Transform 位置）
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    float radius = 0.3f;
    float height = 1.8f;
    float slopeLimitDegrees = 45.0f;
    float mass = 80.0f;
    float friction = 0.2f;
    bool enhancedSticking = false;
    // 默认独占 bit30（与 CharacterController3D::kDefaultLayer 一致）：查询/地面复核剔除该位。
    u32 layer = 0x40000000u;
    u32 mask = 0xFFFFFFFFu;
};

namespace character3d_detail {
inline constexpr u32 kCollisionFlagGrounded = 1u << 0;
inline constexpr u32 kCollisionFlagSteep = 1u << 1;
inline constexpr u32 kCollisionFlagContact = 1u << 2;
} // namespace character3d_detail

struct MoveResult3D {
    bool grounded = false;
    bool supported = false;
    bool contact = false;
    CharacterGroundState3D groundState = CharacterGroundState3D::InAir;
    glm::vec3 position{0.0f, 0.0f, 0.0f}; // 胶囊几何中心
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    glm::vec3 groundNormal{0.0f, 1.0f, 0.0f};
    glm::vec3 groundPosition{0.0f, 0.0f, 0.0f};
    glm::vec3 groundVelocity{0.0f, 0.0f, 0.0f};
    glm::vec3 platformDelta{0.0f, 0.0f, 0.0f};
    BodyHandle groundBody{};
    u32 collisionFlags = 0;
};

class ICharacterBridge3D {
public:
    virtual ~ICharacterBridge3D() = default;

    ICharacterBridge3D(const ICharacterBridge3D&) = delete;
    ICharacterBridge3D& operator=(const ICharacterBridge3D&) = delete;

    [[nodiscard]] virtual CharacterHandle3D CreateCharacter(const CharacterDesc3D& desc) = 0;
    virtual void DestroyCharacter(CharacterHandle3D handle) = 0;
    [[nodiscard]] virtual usize CharacterCount() const noexcept = 0;
    // 角色物理体在事件队列里的 userData 句柄（映射回实体用）
    [[nodiscard]] virtual BodyHandle CharacterEventBody(CharacterHandle3D handle) const = 0;

    virtual void SetCharacterVelocity(CharacterHandle3D handle, const glm::vec3& velocity) = 0;
    virtual void SetCharacterTransform(CharacterHandle3D handle, const glm::vec3& center,
                                       const glm::quat& rotation) = 0;
    [[nodiscard]] virtual bool GetCharacterState(CharacterHandle3D handle,
                                                 glm::vec3& outCenter, glm::quat& outRotation,
                                                 glm::vec3& outVelocity) const = 0;

    // 必须在 PhysicsSystem::Update 之后对每个角色调用（全工程仅 PhysicsSystem3D::Step 一处）。
    virtual MoveResult3D PostSimulation(CharacterHandle3D handle, float fixedDt,
                                        float maxSeparationDistance) = 0;
    [[nodiscard]] virtual MoveResult3D GetLastResult(CharacterHandle3D handle) const = 0;

    // 以角色胶囊从 startCenter/rotation 扫掠 displacement，取最近命中（跳过传感器与自身）。
    [[nodiscard]] virtual bool SweepCharacter(CharacterHandle3D handle,
                                              const glm::vec3& startCenter,
                                              const glm::quat& rotation,
                                              const glm::vec3& displacement,
                                              HitInfo3D& out) const = 0;
    // 角色胶囊在 center/rotation 处与世界的实体重叠（跳过传感器与自身）。
    virtual usize OverlapCharacter(CharacterHandle3D handle, const glm::vec3& center,
                                   const glm::quat& rotation, HitInfo3D* out,
                                   usize capacity) const = 0;

protected:
    ICharacterBridge3D() = default;
};

} // namespace gs
