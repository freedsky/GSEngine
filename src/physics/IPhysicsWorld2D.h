#pragma once

// ---- 2D 物理世界抽象接口（§4.1）-----------------------------------------------
//
// 纯抽象、零第三方依赖：框架层与测试只面向本接口。实现位于
// physics/backend/box2d/（Box2DWorld2D），Box2D 类型一次都不出现在这里。
//
// 约定：
//   - 全部值语义：BodyDesc2D / ShapeDesc2D / HitInfo2D 是 glm + POD；
//   - 坐标/速度/力/冲量一律引擎单位（像素），换算只在后端 Conv 内；
//   - 失败即空操作：无效句柄/未实装路径 → 告警 + 空返回，不崩不抛。

#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "physics/PhysicsTypes.h"

namespace gs {

class IPhysicsWorld2D {
public:
    virtual ~IPhysicsWorld2D() = default;

    IPhysicsWorld2D(const IPhysicsWorld2D&) = delete;
    IPhysicsWorld2D& operator=(const IPhysicsWorld2D&) = delete;

    // ---- 刚体 ----
    [[nodiscard]] virtual BodyHandle CreateBody(const BodyDesc2D& desc) = 0;
    virtual void DestroyBody(BodyHandle body) = 0;

    // ---- 形状（复合碰撞体入口；M9.2 开放多形状）----
    [[nodiscard]] virtual ShapeId AddShape(BodyHandle body, const ShapeDesc2D& shape) = 0;
    virtual void RemoveShape(BodyHandle body, ShapeId shape) = 0;

    // ---- 变换与状态 ----
    virtual void SetTransform(BodyHandle body, const glm::vec2& position, float radians) = 0;
    [[nodiscard]] virtual BodyState2D GetState(BodyHandle body) const = 0;

    // ---- 运行期刚体属性（组件参数对账用；M9.2）----
    virtual void SetBodyType(BodyHandle body, BodyType type) = 0;
    virtual void SetGravityScale(BodyHandle body, float gravityScale) = 0;
    virtual void SetLinearDamping(BodyHandle body, float damping) = 0;
    virtual void SetAngularDamping(BodyHandle body, float damping) = 0;
    virtual void SetMotionLocks(BodyHandle body, bool lockLinearX, bool lockLinearY,
                                bool lockRotation) = 0;
    virtual void SetBullet(BodyHandle body, bool bullet) = 0;
    // mass <= 0 恢复为按 density 自动计算；>0 为显式质量覆盖（kg）。
    virtual void SetMass(BodyHandle body, float mass) = 0;
    [[nodiscard]] virtual float GetMass(BodyHandle body) const = 0;

    // ---- 速度 / 力 / 冲量 / 运动学目标 ----
    virtual void SetLinearVelocity(BodyHandle body, const glm::vec2& velocity) = 0;
    virtual void SetAngularVelocity(BodyHandle body, float radiansPerSecond) = 0;
    virtual void AddForce(BodyHandle body, const glm::vec2& force) = 0;
    virtual void AddForceAtPoint(BodyHandle body, const glm::vec2& force,
                                 const glm::vec2& worldPoint) = 0;
    virtual void AddTorque(BodyHandle body, float torque) = 0;
    virtual void AddImpulse(BodyHandle body, const glm::vec2& impulse) = 0;
    virtual void AddImpulseAtPoint(BodyHandle body, const glm::vec2& impulse,
                                   const glm::vec2& worldPoint) = 0;
    virtual void AddAngularImpulse(BodyHandle body, float impulse) = 0;
    virtual void ClearForces(BodyHandle body) = 0;
    virtual void SetKinematicTarget(BodyHandle body, const glm::vec2& position,
                                    float radians) = 0;
    // kinematic 体按 deltaSeconds 内抵达目标位姿（MoveKinematic 语义）。
    virtual void MoveKinematic(BodyHandle body, const glm::vec2& position, float radians,
                               float deltaSeconds) = 0;

    // ---- 关节（M9.2：distance / revolute；prismatic 留 M10）----
    [[nodiscard]] virtual JointHandle CreateJoint(const JointDesc2D& desc) = 0;
    virtual void DestroyJoint(JointHandle joint) = 0;

    // ---- 世界推进 ----
    virtual void SetGravity(const glm::vec2& gravity) = 0;
    virtual void Step(float fixedDeltaSeconds) = 0;

    // 取出自上次调用以来的 begin/end 事件（取走即清空）。
    virtual void DrainEvents(std::vector<PhysicsEvent2D>& out) = 0;

    // ---- 查询 ----
    [[nodiscard]] virtual bool Raycast(const Ray2D& ray, float maxDistance, u32 layerMask,
                                       HitInfo2D& out) = 0;
    [[nodiscard]] virtual usize Overlap(const ShapeDesc2D& shape, const glm::vec2& position,
                                        float radians, u32 layerMask, HitInfo2D* out,
                                        usize capacity) = 0;

protected:
    IPhysicsWorld2D() = default;
};

} // namespace gs
