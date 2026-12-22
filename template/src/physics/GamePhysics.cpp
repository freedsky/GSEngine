// 物理门面的唯一实现文件：引擎物理类型只在这里出现（见 GamePhysics.h 的说明）。

#include "physics/GamePhysics.h"

#include <memory>
#include <unordered_map>

#include "physics/IPhysicsWorld3D.h"
#include "foundation/PhysicsFactory.h"
#include "physics/PhysicsTypes.h"

namespace gs {

namespace {

std::unique_ptr<IPhysicsWorld3D> g_World;
std::unordered_map<int, BodyHandle> g_Bodies;
int g_NextBodyId = 1;

glm::vec3 ToEngine(const Vec3& value) { return glm::vec3{value.x, value.y, value.z}; }
Vec3 FromEngine(const glm::vec3& value) { return Vec3{value.x, value.y, value.z}; }

BodyHandle* FindBody(BodyId id) {
    const auto it = g_Bodies.find(id);
    return it == g_Bodies.end() ? nullptr : &it->second;
}

} // namespace

bool PhysicsInit(const Vec3& gravity) {
    PhysicsShutdown();
    PhysicsSettings3D settings{};
    settings.gravity = ToEngine(gravity);
    g_World = CreatePhysicsWorld3D(settings);
    if (g_World == nullptr) {
        return false;
    }
    g_NextBodyId = 1;
    return true;
}

void PhysicsShutdown() {
    g_Bodies.clear();
    g_World.reset();
    g_NextBodyId = 1;
}

BodyId AddBoxBody(const Vec3& position, const Vec3& halfExtents, float mass) {
    if (g_World == nullptr || halfExtents.x <= 0.0f || halfExtents.y <= 0.0f ||
        halfExtents.z <= 0.0f) {
        return -1;
    }

    BodyDesc3D desc{};
    desc.type = mass > 0.0f ? BodyType::Dynamic : BodyType::Static;
    desc.position = ToEngine(position);
    const BodyHandle body = g_World->CreateBody(desc);
    if (body.IsNull()) {
        return -1;
    }

    ShapeDesc3D shape{};
    shape.type = ShapeType3D::Box;
    shape.halfExtents = ToEngine(halfExtents);
    if (mass > 0.0f) {
        const float volume = 8.0f * halfExtents.x * halfExtents.y * halfExtents.z;
        shape.density = mass / volume; // 由密度换算成显式质量（引擎按密度×体积推质量）
    }
    const ShapeId added = g_World->AddShape(body, shape);
    if (added.IsNull()) {
        g_World->DestroyBody(body);
        return -1;
    }
    const BodyId id = g_NextBodyId++;
    g_Bodies.emplace(id, body);
    return id;
}

void RemoveBody(BodyId body) {
    if (g_World == nullptr) {
        return;
    }
    const auto it = g_Bodies.find(body);
    if (it == g_Bodies.end()) {
        return;
    }
    g_World->DestroyBody(it->second);
    g_Bodies.erase(it);
}

void SetVelocity(BodyId body, const Vec3& velocity) {
    if (g_World == nullptr) {
        return;
    }
    if (const BodyHandle* handle = FindBody(body)) {
        g_World->SetLinearVelocity(*handle, ToEngine(velocity));
    }
}

void SetGravity(const Vec3& gravity) {
    if (g_World != nullptr) {
        g_World->SetGravity(ToEngine(gravity));
    }
}

bool GetBodyPosition(BodyId body, Vec3& outPosition) {
    if (g_World == nullptr) {
        return false;
    }
    const BodyHandle* handle = FindBody(body);
    if (handle == nullptr) {
        return false;
    }
    const BodyState3D state = g_World->GetState(*handle);
    outPosition = FromEngine(state.position);
    return true;
}

void PhysicsStep(float fixedDt) {
    if (g_World != nullptr && fixedDt > 0.0f) {
        g_World->Step(fixedDt);
    }
}

bool Raycast(const Vec3& from, const Vec3& direction, float maxDistance, RayHit& outHit) {
    outHit = RayHit{};
    if (g_World == nullptr || maxDistance <= 0.0f) {
        return false;
    }
    Ray3D ray{};
    ray.origin = ToEngine(from);
    ray.direction = ToEngine(direction);
    if (glm::dot(ray.direction, ray.direction) <= 1.0e-12f) {
        return false;
    }
    HitInfo3D hit{};
    if (!g_World->Raycast(ray, maxDistance, 0xFFFFFFFFu, hit)) {
        return false;
    }
    outHit.hit = true;
    outHit.distance = hit.distance;
    outHit.point = FromEngine(hit.point);
    outHit.normal = FromEngine(hit.normal);
    return true;
}

} // namespace gs
