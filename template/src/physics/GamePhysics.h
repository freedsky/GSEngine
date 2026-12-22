#pragma once

// 项目侧物理门面（模板自带，项目代码只通过这里使用物理）。
//
// 为什么有这一层：
//   引擎物理（PhysicsFactory / IPhysicsWorld3D / 各 Collider* 组件）还在演进。
//   游戏代码只认这里的值类型与句柄，不出现任何引擎物理类型；将来引擎物理重构时，
//   只需要改 GamePhysics.cpp 里的转调实现，玩法代码一行不动。
//
// 坐标约定：与引擎 3D 一致，1 单位 = 1 米，世界 Y 向上。

namespace gs {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct RayHit {
    bool hit = false;
    float distance = 0.0f;
    Vec3 point{};
    Vec3 normal{};
};

using BodyId = int; // < 0 表示无效句柄

// 创建/销毁进程级物理世界（重复 Init 会先关掉旧世界）。
bool PhysicsInit(const Vec3& gravity = Vec3{0.0f, -9.8f, 0.0f});
void PhysicsShutdown();

// 添加盒体：mass <= 0 为静态体，> 0 为动态体。
BodyId AddBoxBody(const Vec3& position, const Vec3& halfExtents, float mass);
void RemoveBody(BodyId body);

void SetVelocity(BodyId body, const Vec3& velocity);
void SetGravity(const Vec3& gravity);
bool GetBodyPosition(BodyId body, Vec3& outPosition);

// 推进固定步（建议在 Layer::OnFixedUpdate 里按 1/60 调用）。
void PhysicsStep(float fixedDt);

// 射线检测：from 出发、direction 为方向（内部归一化），最长 maxDistance。
bool Raycast(const Vec3& from, const Vec3& direction, float maxDistance, RayHit& outHit);

} // namespace gs
