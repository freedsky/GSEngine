#pragma once

// ---- 3D 物理世界抽象接口（§4.1，与 2D 对称）-----------------------------------
//
// 纯抽象、零第三方依赖：实现位于 physics/backend/jolt/（JoltWorld3D），
// Jolt 类型一次都不出现在这里。前端/框架/测试只认识本文件与 PhysicsTypes.h。

#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "core/Types.h"
#include "physics/PhysicsTypes.h"

namespace gs {

class IPhysicsWorld3D {
public:
    virtual ~IPhysicsWorld3D() = default;

    IPhysicsWorld3D(const IPhysicsWorld3D&) = delete;
    IPhysicsWorld3D& operator=(const IPhysicsWorld3D&) = delete;

    // ---- 刚体 ----
    [[nodiscard]] virtual BodyHandle CreateBody(const BodyDesc3D& desc) = 0;
    virtual void DestroyBody(BodyHandle body) = 0;

    // ---- 形状 ----
    [[nodiscard]] virtual ShapeId AddShape(BodyHandle body, const ShapeDesc3D& shape) = 0;
    virtual void RemoveShape(BodyHandle body, ShapeId shape) = 0;

    // ---- 变换与状态 ----
    virtual void SetTransform(BodyHandle body, const glm::vec3& position,
                              const glm::quat& rotation) = 0;
    [[nodiscard]] virtual BodyState3D GetState(BodyHandle body) const = 0;

    // ---- 速度 / 力 / 运动学目标 ----
    virtual void SetLinearVelocity(BodyHandle body, const glm::vec3& velocity) = 0;
    virtual void SetAngularVelocity(BodyHandle body, const glm::vec3& radiansPerSecond) = 0;
    virtual void AddForce(BodyHandle body, const glm::vec3& force) = 0;
    virtual void AddForceAtPoint(BodyHandle body, const glm::vec3& force,
                                 const glm::vec3& worldPoint) = 0;
    virtual void AddImpulse(BodyHandle body, const glm::vec3& impulse) = 0;
    virtual void SetKinematicTarget(BodyHandle body, const glm::vec3& position,
                                    const glm::quat& rotation) = 0;

    // ---- 世界推进 ----
    virtual void SetGravity(const glm::vec3& gravity) = 0;
    virtual void Step(float fixedDeltaSeconds) = 0;

    // 取出自上次调用以来的 begin/end 事件（取走即清空）。
    virtual void DrainEvents(std::vector<PhysicsEvent3D>& out) = 0;

    // ---- 查询（layerMask 口径与 2D 一致：命中条件为 (body.layer & layerMask) 且 body.mask != 0）----
    [[nodiscard]] virtual bool Raycast(const Ray3D& ray, float maxDistance, u32 layerMask,
                                       HitInfo3D& out) = 0;
    [[nodiscard]] virtual usize Overlap(const ShapeDesc3D& shape, const glm::vec3& position,
                                        const glm::quat& rotation, u32 layerMask, HitInfo3D* out,
                                        usize capacity) = 0;
    // 形状扫掠（预测移动）：shape 以 position/rotation 为起点沿 displacement 线性移动，
    // 取最近命中；ignoreBody 非空时排除该刚体（避免命中自身）。
    // out.fraction ∈ [0,1] 相对 displacement；out.distance = fraction * |displacement|。
    [[nodiscard]] virtual bool ShapeCast(const ShapeDesc3D& shape, const glm::vec3& position,
                                         const glm::quat& rotation, const glm::vec3& displacement,
                                         u32 layerMask, HitInfo3D& out,
                                         BodyHandle ignoreBody = BodyHandle{}) = 0;

protected:
    IPhysicsWorld3D() = default;
};

} // namespace gs
