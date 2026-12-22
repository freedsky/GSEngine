#pragma once

// ---- Box2DWorld2D -----------------------------------------------------------
// IPhysicsWorld2D 的 Box2D v3 实现。
// 所有 box2d 头文件只在 src/physics/backend/box2d/ 内出现（pimpl 隔离）；
// 本头本身不出现任何 b2* 类型。
//
// M9.0：构造即创建/销毁 b2World（含句柄映射与事件缓冲的占位成员）；
// 实体/形状/查询/事件在 M9.1/M9.2 实装。

#include <memory>

#include "physics/IPhysicsWorld2D.h"
#include "physics/PhysicsSettings.h"

namespace gs {

class Box2DWorld2D final : public IPhysicsWorld2D {
public:
    Box2DWorld2D();
    explicit Box2DWorld2D(const PhysicsSettings2D& settings);
    ~Box2DWorld2D() override;

    Box2DWorld2D(const Box2DWorld2D&) = delete;
    Box2DWorld2D& operator=(const Box2DWorld2D&) = delete;

    [[nodiscard]] BodyHandle CreateBody(const BodyDesc2D& desc) override;
    void DestroyBody(BodyHandle body) override;

    [[nodiscard]] ShapeId AddShape(BodyHandle body, const ShapeDesc2D& shape) override;
    void RemoveShape(BodyHandle body, ShapeId shape) override;

    void SetTransform(BodyHandle body, const glm::vec2& position, float radians) override;
    [[nodiscard]] BodyState2D GetState(BodyHandle body) const override;

    void SetBodyType(BodyHandle body, BodyType type) override;
    void SetGravityScale(BodyHandle body, float gravityScale) override;
    void SetLinearDamping(BodyHandle body, float damping) override;
    void SetAngularDamping(BodyHandle body, float damping) override;
    void SetMotionLocks(BodyHandle body, bool lockLinearX, bool lockLinearY,
                        bool lockRotation) override;
    void SetBullet(BodyHandle body, bool bullet) override;
    void SetMass(BodyHandle body, float mass) override;
    [[nodiscard]] float GetMass(BodyHandle body) const override;

    void SetLinearVelocity(BodyHandle body, const glm::vec2& velocity) override;
    void SetAngularVelocity(BodyHandle body, float radiansPerSecond) override;
    void AddForce(BodyHandle body, const glm::vec2& force) override;
    void AddForceAtPoint(BodyHandle body, const glm::vec2& force,
                         const glm::vec2& worldPoint) override;
    void AddTorque(BodyHandle body, float torque) override;
    void AddImpulse(BodyHandle body, const glm::vec2& impulse) override;
    void AddImpulseAtPoint(BodyHandle body, const glm::vec2& impulse,
                           const glm::vec2& worldPoint) override;
    void AddAngularImpulse(BodyHandle body, float impulse) override;
    void ClearForces(BodyHandle body) override;
    void SetKinematicTarget(BodyHandle body, const glm::vec2& position, float radians) override;
    void MoveKinematic(BodyHandle body, const glm::vec2& position, float radians,
                       float deltaSeconds) override;

    [[nodiscard]] JointHandle CreateJoint(const JointDesc2D& desc) override;
    void DestroyJoint(JointHandle joint) override;

    void SetGravity(const glm::vec2& gravity) override;
    void Step(float fixedDeltaSeconds) override;
    void DrainEvents(std::vector<PhysicsEvent2D>& out) override;

    [[nodiscard]] bool Raycast(const Ray2D& ray, float maxDistance, u32 layerMask,
                               HitInfo2D& out) override;
    [[nodiscard]] usize Overlap(const ShapeDesc2D& shape, const glm::vec2& position,
                                float radians, u32 layerMask, HitInfo2D* out,
                                usize capacity) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace gs
