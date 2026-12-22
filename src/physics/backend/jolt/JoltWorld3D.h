#pragma once

// ---- JoltWorld3D ------------------------------------------------------------
// IPhysicsWorld3D 的 Jolt Physics 5.7 实现。
// 所有 Jolt 头文件只在 src/physics/backend/jolt/ 内出现（pimpl 隔离）；
// 本头本身不出现任何 JPH:: 类型。
//
// M9.3：实体/变换/形状（box/sphere）/事件闭环；M9.4：全形状/过滤/查询。

#include <memory>

#include "physics/IPhysicsWorld3D.h"
#include "physics/PhysicsSettings.h"

namespace gs {

class ICharacterBridge3D;

class JoltWorld3D final : public IPhysicsWorld3D {
public:
    JoltWorld3D();
    explicit JoltWorld3D(const PhysicsSettings3D& settings);
    ~JoltWorld3D() override;

    JoltWorld3D(const JoltWorld3D&) = delete;
    JoltWorld3D& operator=(const JoltWorld3D&) = delete;

    [[nodiscard]] BodyHandle CreateBody(const BodyDesc3D& desc) override;
    void DestroyBody(BodyHandle body) override;

    [[nodiscard]] ShapeId AddShape(BodyHandle body, const ShapeDesc3D& shape) override;
    void RemoveShape(BodyHandle body, ShapeId shape) override;

    void SetTransform(BodyHandle body, const glm::vec3& position,
                      const glm::quat& rotation) override;
    [[nodiscard]] BodyState3D GetState(BodyHandle body) const override;

    void SetLinearVelocity(BodyHandle body, const glm::vec3& velocity) override;
    void SetAngularVelocity(BodyHandle body, const glm::vec3& radiansPerSecond) override;
    void AddForce(BodyHandle body, const glm::vec3& force) override;
    void AddForceAtPoint(BodyHandle body, const glm::vec3& force,
                         const glm::vec3& worldPoint) override;
    void AddImpulse(BodyHandle body, const glm::vec3& impulse) override;
    void SetKinematicTarget(BodyHandle body, const glm::vec3& position,
                            const glm::quat& rotation) override;

    void SetGravity(const glm::vec3& gravity) override;
    void Step(float fixedDeltaSeconds) override;
    void DrainEvents(std::vector<PhysicsEvent3D>& out) override;

    [[nodiscard]] bool Raycast(const Ray3D& ray, float maxDistance, u32 layerMask,
                               HitInfo3D& out) override;
    [[nodiscard]] usize Overlap(const ShapeDesc3D& shape, const glm::vec3& position,
                                const glm::quat& rotation, u32 layerMask, HitInfo3D* out,
                                usize capacity) override;
    [[nodiscard]] bool ShapeCast(const ShapeDesc3D& shape, const glm::vec3& position,
                                 const glm::quat& rotation, const glm::vec3& displacement,
                                 u32 layerMask, HitInfo3D& out,
                                 BodyHandle ignoreBody = BodyHandle{}) override;

    // M9.6：创建与当前世界绑定的角色桥接（不属于 IPhysicsWorld3D）。
    [[nodiscard]] std::unique_ptr<ICharacterBridge3D> CreateCharacterBridge3D();

private:
    friend class JoltCharacterBridge;

    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace gs
