#include "framework/physics/PhysicsSystem2D.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_inverse.hpp>

#include "core/Event.h"
#include "core/Log.h"
#include "core/Profiler.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/physics/CharacterController2D.h"
#include "framework/physics/Collider2D.h"
#include "framework/physics/Rigidbody2D.h"
#include "framework/gui/UILayout.h"
#include "physics/IPhysicsWorld2D.h"

namespace gs {
namespace {

u64 PackHandle(Handle handle) noexcept {
    return (static_cast<u64>(handle.generation) << 32) | static_cast<u64>(handle.index);
}

Handle UnpackHandle(u64 packed) noexcept {
    return Handle{static_cast<u32>(packed & 0xFFFFFFFFull),
                  static_cast<u32>(packed >> 32)};
}

BodyType ToBodyType(Rigidbody2D::Type type) noexcept {
    switch (type) {
        case Rigidbody2D::Type::Static:
            return BodyType::Static;
        case Rigidbody2D::Type::Dynamic:
            return BodyType::Dynamic;
        case Rigidbody2D::Type::Kinematic:
            return BodyType::Kinematic;
    }
    return BodyType::Static;
}

const char* BodyTypeName(BodyType type) noexcept {
    switch (type) {
        case BodyType::Static:
            return "static";
        case BodyType::Dynamic:
            return "dynamic";
        case BodyType::Kinematic:
            return "kinematic";
    }
    return "static";
}

constexpr float kPi = 3.14159265358979323846f;
constexpr float kProbeRangeEpsilonPx = 1.0e-3f;
constexpr float kClearanceEpsilonPx = 1.0e-3f;
constexpr float kSlopeCosEpsilon = 1.0e-4f;
constexpr float kUpNormalEpsilon = 1.0e-4f;
constexpr float kTangentEpsilon = 1.0e-5f;
constexpr float kInputEpsilon = 1.0e-5f;
constexpr float kStepEdgeInsetScale = 1.0f; // 台阶落点向台面内侧的余量 = skinWidth * 该系数
// 地面探测覆盖到接近竖直的陡坡（仅用于识别 onSteepSlope；可行走判定仍由 maxSlopeAngle 过滤）
constexpr float kMaxGroundProbeSlopeAngleDeg = 85.0f;
constexpr int kMaxTriggerSkipPasses = 16;

bool NormalizeSafe(const glm::vec2& value, glm::vec2& out) noexcept {
    const float length = glm::length(value);
    if (!std::isfinite(length) || !(length > 1.0e-6f)) {
        return false;
    }
    out = value / length;
    return true;
}

// 可行走坡面法线：朝上（y 向下坐标系里 n.y < 0）且与竖直方向夹角不超过 slopeLimit。
bool IsWalkableNormal(const glm::vec2& normal, float cosLimit) noexcept {
    return normal.y < -kUpNormalEpsilon && (-normal.y) >= cosLimit - kSlopeCosEpsilon;
}

ShapeDesc2D MakeCapsuleQuery(const CharacterController2D& controller) noexcept {
    ShapeDesc2D shape;
    shape.type = ShapeType2D::Capsule;
    shape.radius = controller.radius;
    shape.height = controller.height;
    shape.density = 1.0f;
    shape.friction = 0.0f;
    shape.restitution = 0.0f;
    return shape;
}

float NormalizeAngle(float radians) {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kTwoPi = 6.28318530717958647692f;
    while (radians > kPi) {
        radians -= kTwoPi;
    }
    while (radians < -kPi) {
        radians += kTwoPi;
    }
    return radians;
}

} // namespace

PhysicsSystem2D::PhysicsSystem2D(IPhysicsWorld2D* world,
                                 const PhysicsSettings2D& settings) noexcept
    : m_World(world), m_Settings(settings) {}

PhysicsSystem2D::~PhysicsSystem2D() {
    if (m_World != nullptr) {
        for (auto& [key, binding] : m_Bindings) {
            (void)key;
            m_World->DestroyBody(binding.body);
        }
        for (auto& [key, binding] : m_Characters) {
            (void)key;
            m_World->DestroyBody(binding.body);
        }
    }
    m_Bindings.clear();
    m_Characters.clear();
    m_BodyToEntity.clear();
    m_Rejected.clear();
    m_CharacterWarnings.clear();
}

PhysicsSystem2D::BodyParams PhysicsSystem2D::MakeParams(const Rigidbody2D* rigidbody) noexcept {
    BodyParams params;
    if (rigidbody == nullptr) {
        params.type = BodyType::Static;
        return params;
    }
    params.type = ToBodyType(rigidbody->type);
    params.gravityScale = rigidbody->gravityScale;
    params.linearDamping = rigidbody->linearDamping;
    params.angularDamping = rigidbody->angularDamping;
    params.fixedRotation = rigidbody->fixedRotation;
    params.lockLinearX = rigidbody->lockLinearX;
    params.lockLinearY = rigidbody->lockLinearY;
    params.bullet = rigidbody->bullet;
    params.mass = rigidbody->mass;
    return params;
}

bool PhysicsSystem2D::SameParams(const BodyParams& a, const BodyParams& b) noexcept {
    return a.type == b.type && a.gravityScale == b.gravityScale &&
           a.linearDamping == b.linearDamping && a.angularDamping == b.angularDamping &&
           a.fixedRotation == b.fixedRotation && a.lockLinearX == b.lockLinearX &&
           a.lockLinearY == b.lockLinearY && a.bullet == b.bullet && a.mass == b.mass;
}

bool PhysicsSystem2D::SameShapeDesc(const ShapeDesc2D& a, const ShapeDesc2D& b) noexcept {
    if (a.type != b.type || a.halfExtents.x != b.halfExtents.x ||
        a.halfExtents.y != b.halfExtents.y || a.radius != b.radius || a.height != b.height ||
        a.vertexCount != b.vertexCount || a.offset.x != b.offset.x ||
        a.offset.y != b.offset.y || a.radians != b.radians || a.density != b.density ||
        a.friction != b.friction || a.restitution != b.restitution ||
        a.isTrigger != b.isTrigger || a.filter.layer != b.filter.layer ||
        a.filter.mask != b.filter.mask) {
        return false;
    }
    for (u8 i = 0; i < a.vertexCount; ++i) {
        if (a.vertices[i].x != b.vertices[i].x || a.vertices[i].y != b.vertices[i].y) {
            return false;
        }
    }
    return true;
}

u64 PhysicsSystem2D::RejectionSignature(const BodyParams& params,
                                        const std::vector<ShapeDesc2D>& shapes) noexcept {
    u64 hash = 1469598103934665603ull;
    const auto mix = [&hash](u64 value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    const auto mixFloat = [&mix](float value) {
        mix(static_cast<u64>(std::hash<float>{}(value)));
    };
    mix(static_cast<u64>(params.type));
    mixFloat(params.gravityScale);
    mixFloat(params.linearDamping);
    mixFloat(params.angularDamping);
    mix(static_cast<u64>(params.fixedRotation) | (static_cast<u64>(params.lockLinearX) << 1) |
        (static_cast<u64>(params.lockLinearY) << 2) | (static_cast<u64>(params.bullet) << 3));
    mixFloat(params.mass);
    mix(shapes.size());
    for (const ShapeDesc2D& shape : shapes) {
        mix(static_cast<u64>(shape.type));
        mixFloat(shape.halfExtents.x);
        mixFloat(shape.halfExtents.y);
        mixFloat(shape.radius);
        mixFloat(shape.height);
        mix(shape.vertexCount);
        for (u8 i = 0; i < shape.vertexCount; ++i) {
            mixFloat(shape.vertices[i].x);
            mixFloat(shape.vertices[i].y);
        }
        mixFloat(shape.offset.x);
        mixFloat(shape.offset.y);
        mixFloat(shape.radians);
        mixFloat(shape.density);
        mixFloat(shape.friction);
        mixFloat(shape.restitution);
        mix(static_cast<u64>(shape.isTrigger));
        mix(shape.filter.layer);
        mix(shape.filter.mask);
    }
    return hash;
}

void PhysicsSystem2D::PreStep(Scene& scene) {
    if (m_World == nullptr) {
        return;
    }
    GS_PROFILE_SCOPE("PHYS Sync");
    PruneBindings(scene);
    PruneCharacters(scene);
    DiscoverBindings(scene);
    DiscoverCharacters(scene);
    ReconcileBindings(scene);
    ReconcileCharacters(scene);
    SyncTransformsFromScene(scene);
    SyncCharacterTransformsFromScene(scene);
}

void PhysicsSystem2D::Step(float deltaSeconds) {
    if (m_World == nullptr || !std::isfinite(deltaSeconds) || !(deltaSeconds > 0.0f)) {
        return;
    }
    const float fixedDt = m_Settings.fixedDt;
    const int maxSubSteps = std::max(m_Settings.maxSubSteps, 1);
    if (!(fixedDt > 0.0f)) {
        return;
    }
    GS_PROFILE_SCOPE("PHYS Step");
    const float maxAccumulator = fixedDt * static_cast<float>(maxSubSteps);
    const float sum = m_Accumulator + deltaSeconds;
    if (sum > maxAccumulator) {
        if (!m_WarnedAccumulatorClamp) {
            m_WarnedAccumulatorClamp = true;
            GS_LOG_WARN("PhysicsSystem2D: 帧间隔过大，累加器已钳制到 {} 个固定步（{} s）",
                        maxSubSteps, maxAccumulator);
        }
        m_Accumulator = maxAccumulator;
    } else {
        m_Accumulator = sum;
    }

    int steps = 0;
    while (m_Accumulator >= fixedDt && steps < maxSubSteps) {
        SimulateCharacters(fixedDt);
        m_World->Step(fixedDt);
        for (auto& [key, binding] : m_Characters) {
            (void)key;
            if (binding.controller != nullptr) {
                binding.controller->m_Velocity = m_World->GetState(binding.body).linearVelocity;
            }
        }
        m_Accumulator -= fixedDt;
        ++steps;
    }
    if (m_Accumulator < 0.0f) {
        m_Accumulator = 0.0f;
    }
}

void PhysicsSystem2D::PostStep(Scene& scene) {
    if (m_World == nullptr) {
        return;
    }
    ForwardEvents(scene);
    WriteBackTransforms(scene);
    WriteBackCharacterTransforms(scene);
}

void PhysicsSystem2D::PruneBindings(Scene& scene) {
    for (auto it = m_Rejected.begin(); it != m_Rejected.end();) {
        Entity* entity = scene.Find(UnpackHandle(it->first));
        if (entity == nullptr || !entity->active || entity->Get<Collider2D>() == nullptr) {
            it = m_Rejected.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_Bindings.begin(); it != m_Bindings.end();) {
        const Binding& binding = it->second;
        Entity* entity = scene.Find(binding.entity);
        const bool stillValid = entity != nullptr && entity->active &&
                                entity->Get<Collider2D>() != nullptr;
        if (stillValid) {
            ++it;
            continue;
        }
        m_World->DestroyBody(binding.body);
        m_BodyToEntity.erase(PackHandle(binding.body));
        it = m_Bindings.erase(it);
    }
}

void PhysicsSystem2D::DiscoverBindings(Scene& scene) {
    std::vector<Entity*> candidates;
    scene.ForEachEntity([&candidates](Entity& entity) {
        if (!entity.active || entity.id.IsNull()) {
            return;
        }
        if (entity.Get<Collider2D>() == nullptr) {
            return;
        }
        if (entity.Has<gui::UILayout>()) {
            return;
        }
        candidates.push_back(&entity);
    });

    for (Entity* entity : candidates) {
        const u64 entityKey = PackHandle(entity->id);
        if (m_Bindings.find(entityKey) != m_Bindings.end()) {
            continue;
        }

        const Collider2D* collider = entity->Get<Collider2D>();
        const Rigidbody2D* rigidbody = entity->Get<Rigidbody2D>();
        const BodyParams params = MakeParams(rigidbody);
        const std::vector<ShapeDesc2D> shapeDescs = collider->ToShapeDescs2D();
        const u64 rejectSignature = RejectionSignature(params, shapeDescs);
        if (const auto rejected = m_Rejected.find(entityKey);
            rejected != m_Rejected.end() && rejected->second == rejectSignature) {
            continue;
        }
        bool shapesValid = true;
        for (const ShapeDesc2D& desc : shapeDescs) {
            if (!Collider2D::ValidateShape(desc)) {
                shapesValid = false;
                break;
            }
        }
        if (!shapesValid) {
            GS_LOG_WARN("PhysicsSystem2D: 实体 '{}' 的形状数据非法（尺寸/半径/多边形），"
                        "跳过物理体创建并暂停重试直至形状或刚体参数变更",
                        entity->name);
            m_Rejected[entityKey] = rejectSignature;
            continue;
        }

        BodyDesc2D bodyDesc;
        bodyDesc.position = entity->transform.WorldPosition();
        bodyDesc.radians = entity->transform.WorldRotation();
        bodyDesc.type = params.type;
        bodyDesc.gravityScale = params.gravityScale;
        bodyDesc.linearDamping = params.linearDamping;
        bodyDesc.angularDamping = params.angularDamping;
        bodyDesc.fixedRotation = params.fixedRotation;
        bodyDesc.lockLinearX = params.lockLinearX;
        bodyDesc.lockLinearY = params.lockLinearY;
        bodyDesc.bullet = params.bullet;
        bodyDesc.mass = params.mass;

        const BodyHandle body = m_World->CreateBody(bodyDesc);
        if (body.IsNull()) {
            GS_LOG_WARN("PhysicsSystem2D: 为实体 '{}' 创建物理体失败，已跳过（等待参数变更）",
                        entity->name);
            m_Rejected[entityKey] = rejectSignature;
            continue;
        }

        std::vector<ShapeBinding> shapeBindings;
        shapeBindings.reserve(shapeDescs.size());
        bool allShapesAdded = true;
        bool anyTrigger = false;
        for (const ShapeDesc2D& desc : shapeDescs) {
            const ShapeId shape = m_World->AddShape(body, desc);
            if (shape.IsNull()) {
                allShapesAdded = false;
                break;
            }
            anyTrigger = anyTrigger || desc.isTrigger;
            shapeBindings.push_back(ShapeBinding{shape, desc});
        }
        if (!allShapesAdded) {
            GS_LOG_WARN("PhysicsSystem2D: 为实体 '{}' 添加碰撞形状失败（形状数据非法？），"
                        "回收刚体并暂停重试直至形状或刚体参数变更",
                        entity->name);
            m_World->DestroyBody(body);
            m_Rejected[entityKey] = rejectSignature;
            continue;
        }

        Binding binding;
        binding.entity = entity->id;
        binding.body = body;
        binding.shapes = std::move(shapeBindings);
        binding.params = params;
        // 快照取物理世界实际值：Box2D 用近似三角函数保存旋转，
        // 直接用描述角度会导致静态体首帧被回写微小误差并触发一次多余同步。
        const BodyState2D initialState = m_World->GetState(body);
        binding.worldPosition = initialState.position;
        binding.worldRadians = initialState.radians;
        m_Bindings.emplace(entityKey, binding);
        m_BodyToEntity[PackHandle(body)] = entityKey;
        m_Rejected.erase(entityKey);

        GS_LOG_INFO("PhysicsSystem2D: 创建物理体 '{}'（type={}，shape={}，shapes={}，trigger={}）",
                    entity->name, BodyTypeName(params.type), Collider2D::ShapeName(collider->shape),
                    shapeDescs.size(), anyTrigger);
    }
}

void PhysicsSystem2D::ReconcileBindings(Scene& scene) {
    if (m_World == nullptr) {
        return;
    }
    for (auto it = m_Bindings.begin(); it != m_Bindings.end();) {
        Binding& binding = it->second;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            ++it;
            continue;
        }

        const Rigidbody2D* rigidbody = entity->Get<Rigidbody2D>();
        const BodyParams currentParams = MakeParams(rigidbody);
        if (!SameParams(binding.params, currentParams)) {
            const BodyParams previous = binding.params;
            if (previous.type != currentParams.type) {
                m_World->SetBodyType(binding.body, currentParams.type);
            }
            if (previous.gravityScale != currentParams.gravityScale) {
                m_World->SetGravityScale(binding.body, currentParams.gravityScale);
            }
            if (previous.linearDamping != currentParams.linearDamping) {
                m_World->SetLinearDamping(binding.body, currentParams.linearDamping);
            }
            if (previous.angularDamping != currentParams.angularDamping) {
                m_World->SetAngularDamping(binding.body, currentParams.angularDamping);
            }
            if (previous.fixedRotation != currentParams.fixedRotation ||
                previous.lockLinearX != currentParams.lockLinearX ||
                previous.lockLinearY != currentParams.lockLinearY) {
                m_World->SetMotionLocks(binding.body, currentParams.lockLinearX,
                                        currentParams.lockLinearY, currentParams.fixedRotation);
            }
            if (previous.bullet != currentParams.bullet) {
                m_World->SetBullet(binding.body, currentParams.bullet);
            }
            if (previous.mass != currentParams.mass) {
                m_World->SetMass(binding.body, currentParams.mass);
            }
            binding.params = currentParams;
            GS_LOG_INFO("PhysicsSystem2D: 同步实体 '{}' 刚体属性（type={}，gravityScale={}，"
                        "damping={}/{}，mass={}，fixedRot={}，lockXY={}/{}，bullet={}）",
                        entity->name, BodyTypeName(currentParams.type),
                        currentParams.gravityScale, currentParams.linearDamping,
                        currentParams.angularDamping, currentParams.mass,
                        currentParams.fixedRotation, currentParams.lockLinearX,
                        currentParams.lockLinearY, currentParams.bullet);
        }

        Collider2D* collider = entity->Get<Collider2D>();
        if (collider == nullptr) {
            ++it;
            continue;
        }
        const std::vector<ShapeDesc2D> currentDescs = collider->ToShapeDescs2D();
        bool shapesChanged = currentDescs.size() != binding.shapes.size();
        if (!shapesChanged) {
            for (usize i = 0; i < currentDescs.size(); ++i) {
                if (!SameShapeDesc(currentDescs[i], binding.shapes[i].desc)) {
                    shapesChanged = true;
                    break;
                }
            }
        }
        if (!shapesChanged) {
            ++it;
            continue;
        }

        for (const ShapeBinding& shapeBinding : binding.shapes) {
            m_World->RemoveShape(binding.body, shapeBinding.shape);
        }
        binding.shapes.clear();
        bool allShapesAdded = true;
        for (const ShapeDesc2D& desc : currentDescs) {
            const ShapeId shape = m_World->AddShape(binding.body, desc);
            if (shape.IsNull()) {
                allShapesAdded = false;
                break;
            }
            binding.shapes.push_back(ShapeBinding{shape, desc});
        }
        if (!allShapesAdded) {
            GS_LOG_WARN("PhysicsSystem2D: 实体 '{}' 运行期形状更新失败（非法几何？），回收物理体",
                        entity->name);
            m_World->DestroyBody(binding.body);
            m_BodyToEntity.erase(PackHandle(binding.body));
            it = m_Bindings.erase(it);
            continue;
        }
        GS_LOG_INFO("PhysicsSystem2D: 重建实体 '{}' 碰撞形状（shapes={}）", entity->name,
                    currentDescs.size());
        ++it;
    }
}

void PhysicsSystem2D::SyncTransformsFromScene(Scene& scene) {
    for (auto& [key, binding] : m_Bindings) {
        (void)key;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            continue;
        }
        const glm::vec2 worldPosition = entity->transform.WorldPosition();
        const float worldRadians = entity->transform.WorldRotation();
        const bool moved = glm::length(worldPosition - binding.worldPosition) > 1.0e-3f;
        const bool rotated =
            std::fabs(NormalizeAngle(worldRadians - binding.worldRadians)) > 1.0e-4f;
        if (!moved && !rotated) {
            continue;
        }
        const Rigidbody2D* rigidbody = entity->Get<Rigidbody2D>();
        const bool kinematic = rigidbody != nullptr && rigidbody->type == Rigidbody2D::Type::Kinematic;
        if (kinematic) {
            m_World->SetKinematicTarget(binding.body, worldPosition, worldRadians);
        } else {
            m_World->SetTransform(binding.body, worldPosition, worldRadians);
        }
        binding.worldPosition = worldPosition;
        binding.worldRadians = worldRadians;
    }
}

void PhysicsSystem2D::WriteBackTransforms(Scene& scene) {
    for (auto& [key, binding] : m_Bindings) {
        (void)key;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            continue;
        }
        const BodyState2D state = m_World->GetState(binding.body);
        const bool moved = glm::length(state.position - binding.worldPosition) > 1.0e-3f;
        const bool rotated =
            std::fabs(NormalizeAngle(state.radians - binding.worldRadians)) > 1.0e-4f;
        if (!moved && !rotated) {
            continue;
        }

        Transform& transform = entity->transform;
        if (transform.IsRoot()) {
            const glm::vec3 local = transform.GetLocalPosition();
            transform.SetLocalPosition(glm::vec3{state.position.x, state.position.y, local.z});
            transform.SetLocalRotation(state.radians);
        } else {
            Transform* parent = transform.GetParent();
            const glm::mat4 inverseParent = glm::inverse(parent->WorldMatrix());
            const glm::vec3 currentWorld = transform.WorldPosition3D();
            const glm::vec4 local =
                inverseParent * glm::vec4{state.position.x, state.position.y, currentWorld.z, 1.0f};
            transform.SetLocalPosition(glm::vec3{local.x, local.y, local.z});
            transform.SetLocalRotation(state.radians - parent->WorldRotation());
        }
        binding.worldPosition = state.position;
        binding.worldRadians = state.radians;
    }
}

void PhysicsSystem2D::ForwardEvents(Scene& scene) {
    GS_PROFILE_SCOPE("PHYS Events");
    std::vector<PhysicsEvent2D> events;
    m_World->DrainEvents(events);
    for (const PhysicsEvent2D& event : events) {
        const auto itA = m_BodyToEntity.find(PackHandle(event.bodyA));
        const auto itB = m_BodyToEntity.find(PackHandle(event.bodyB));
        if (itA == m_BodyToEntity.end() || itB == m_BodyToEntity.end()) {
            continue;
        }
        const Handle entityA = UnpackHandle(itA->second);
        const Handle entityB = UnpackHandle(itB->second);
        if (scene.Find(entityA) == nullptr || scene.Find(entityB) == nullptr) {
            continue;
        }
        const bool aCharacter =
            m_Characters.find(PackHandle(entityA)) != m_Characters.end();
        const bool bCharacter =
            m_Characters.find(PackHandle(entityB)) != m_Characters.end();
        // 角色默认不与 trigger 交互（§4.7）：既阻挡/探测跳过，也不向其转发触发事件。
        if (event.isTrigger && (aCharacter || bCharacter)) {
            continue;
        }
        if (event.kind == PhysicsEvent2D::Kind::Begin) {
            scene.QueuePhysicsEvent(std::make_unique<CollisionEnter2DEvent>(
                entityA, entityB, event.point, event.normal, event.impulse, event.isTrigger,
                event.depth));
        } else {
            scene.QueuePhysicsEvent(
                std::make_unique<CollisionExit2DEvent>(entityA, entityB, event.isTrigger));
        }
    }
}

// ---- CharacterController2D（M9.5）------------------------------------------

bool PhysicsSystem2D::IsTriggerHit(const HitInfo2D& hit) const {
    for (const auto& [key, binding] : m_Bindings) {
        (void)key;
        for (const ShapeBinding& shape : binding.shapes) {
            if (shape.shape == hit.shape) {
                return shape.desc.isTrigger;
            }
        }
    }
    return false;
}

bool PhysicsSystem2D::RaycastIgnoringTriggers(const Ray2D& ray, float maxDistance,
                                              u32 layerMask, HitInfo2D& out) const {
    if (m_World == nullptr || !(maxDistance > kProbeRangeEpsilonPx)) {
        return false;
    }
    const float directionLength = glm::length(ray.direction);
    if (!(directionLength > kInputEpsilon)) {
        return false;
    }
    const glm::vec2 direction = ray.direction / directionLength;
    Ray2D current{ray.origin, direction};
    float remaining = maxDistance;
    for (int pass = 0; pass < kMaxTriggerSkipPasses; ++pass) {
        HitInfo2D hit;
        if (!m_World->Raycast(current, remaining, layerMask, hit)) {
            return false;
        }
        if (!IsTriggerHit(hit)) {
            out = hit;
            return true;
        }
        const float advance = hit.distance + kProbeRangeEpsilonPx;
        if (!(advance > 0.0f) || advance >= remaining) {
            return false;
        }
        current.origin += direction * advance;
        remaining -= advance;
    }
    return false;
}

usize PhysicsSystem2D::CountSolidOverlaps(const ShapeDesc2D& shape, const glm::vec2& position,
                                          float radians, u32 layerMask) const {
    if (m_World == nullptr) {
        return 0;
    }
    HitInfo2D hits[16];
    const usize count = m_World->Overlap(shape, position, radians, layerMask, hits, 16);
    usize solid = 0;
    for (usize i = 0; i < count; ++i) {
        if (!IsTriggerHit(hits[i])) {
            ++solid;
        }
    }
    return solid;
}

BodyHandle PhysicsSystem2D::CreateCharacterBody(const CharacterBinding& binding,
                                                const glm::vec2& position,
                                                const glm::vec2& velocity) const {
    BodyDesc2D bodyDesc;
    bodyDesc.type = BodyType::Dynamic;
    bodyDesc.position = position;
    bodyDesc.radians = 0.0f;
    bodyDesc.linearVelocity = velocity;
    bodyDesc.linearDamping = 0.0f;
    bodyDesc.angularDamping = 0.0f;
    // 角色重力由 SimulateCharacter 在固定步内自行积分：坡面切向速度可精确抵消重力，
    // 静止不下滑且 60/30fps 轨迹严格一致。
    bodyDesc.gravityScale = 0.0f;
    bodyDesc.fixedRotation = true;
    bodyDesc.bullet = true;
    const BodyHandle body = m_World->CreateBody(bodyDesc);
    if (body.IsNull()) {
        return body;
    }

    ShapeDesc2D shape;
    shape.type = ShapeType2D::Capsule;
    shape.radius = binding.radius;
    shape.height = binding.height;
    shape.density = 1.0f;
    shape.friction = 0.0f;
    shape.restitution = 0.0f;
    shape.isTrigger = false;
    shape.filter.layer = binding.layer;
    shape.filter.mask = binding.mask;
    if (!Collider2D::ValidateShape(shape)) {
        m_World->DestroyBody(body);
        return BodyHandle{};
    }
    const ShapeId shapeId = m_World->AddShape(body, shape);
    if (shapeId.IsNull()) {
        m_World->DestroyBody(body);
        return BodyHandle{};
    }
    return body;
}

void PhysicsSystem2D::DestroyCharacterBody(CharacterBinding& binding,
                                           bool resetControllerState) {
    if (m_World != nullptr && !binding.body.IsNull()) {
        m_World->DestroyBody(binding.body);
        m_BodyToEntity.erase(PackHandle(binding.body));
    }
    binding.body = BodyHandle{};
    binding.trackValid = false;
    binding.trackBody = BodyHandle{};
    binding.jumpAscent = false;
    if (resetControllerState && binding.controller != nullptr) {
        binding.controller->m_Grounded = false;
        binding.controller->m_OnSteep = false;
        binding.controller->m_Contact = false;
        binding.controller->m_CoyoteTimer = 0.0f;
        binding.controller->m_GroundProbe.active = false;
        binding.controller->m_StepProbe.active = false;
    }
}

void PhysicsSystem2D::PruneCharacters(Scene& scene) {
    for (auto it = m_Characters.begin(); it != m_Characters.end();) {
        CharacterBinding& binding = it->second;
        Entity* entity = scene.Find(binding.entity);
        const CharacterController2D* controller =
            entity != nullptr ? entity->Get<CharacterController2D>() : nullptr;
        const bool conflict =
            entity != nullptr &&
            (entity->Get<Rigidbody2D>() != nullptr || entity->Get<Collider2D>() != nullptr);
        const bool stillValid = entity != nullptr && entity->active && controller != nullptr &&
                                !conflict;
        if (stillValid) {
            ++it;
            continue;
        }
        DestroyCharacterBody(binding, controller != nullptr);
        it = m_Characters.erase(it);
    }
}

void PhysicsSystem2D::DiscoverCharacters(Scene& scene) {
    const auto warnOnce = [this](u64 key, u8 bit) {
        u8& flags = m_CharacterWarnings[key];
        if ((flags & bit) != 0) {
            return false;
        }
        flags |= bit;
        return true;
    };

    std::vector<Entity*> candidates;
    scene.ForEachEntity([&candidates](Entity& entity) {
        if (!entity.active || entity.id.IsNull()) {
            return;
        }
        if (entity.Get<CharacterController2D>() == nullptr) {
            return;
        }
        if (entity.Has<gui::UILayout>()) {
            return;
        }
        candidates.push_back(&entity);
    });

    for (Entity* entity : candidates) {
        const u64 entityKey = PackHandle(entity->id);
        if (m_Characters.find(entityKey) != m_Characters.end()) {
            continue;
        }
        CharacterController2D* controller = entity->Get<CharacterController2D>();
        if (entity->Get<Rigidbody2D>() != nullptr || entity->Get<Collider2D>() != nullptr) {
            if (warnOnce(entityKey, 0x01u)) {
                GS_LOG_WARN("CharacterController2D: 实体 '{}' 同时挂载了 Rigidbody2D/Collider2D"
                            "（与角色控制器互斥），已拒绝创建角色物理体",
                            entity->name);
            }
            continue;
        }
        if (!controller->ValidateParams()) {
            if (warnOnce(entityKey, 0x02u)) {
                GS_LOG_WARN("CharacterController2D: 实体 '{}' 参数非法，已拒绝创建角色物理体",
                            entity->name);
            }
            continue;
        }

        CharacterBinding binding;
        binding.entity = entity->id;
        binding.controller = controller;
        binding.name = entity->name;
        binding.radius = controller->radius;
        binding.height = controller->height;
        binding.layer = controller->layer;
        binding.mask = controller->mask;

        const glm::vec2 position = entity->transform.WorldPosition();
        const BodyHandle body = CreateCharacterBody(binding, position, glm::vec2{0.0f, 0.0f});
        if (body.IsNull()) {
            if (warnOnce(entityKey, 0x04u)) {
                GS_LOG_WARN("CharacterController2D: 为实体 '{}' 创建角色物理体失败，已跳过",
                            entity->name);
            }
            continue;
        }
        binding.body = body;
        const BodyState2D initialState = m_World->GetState(body);
        binding.worldPosition = initialState.position;
        binding.hasSimulated = false;
        m_BodyToEntity[PackHandle(body)] = entityKey;
        m_Characters.emplace(entityKey, binding);
        m_CharacterWarnings.erase(entityKey);

        controller->m_Grounded = false;
        controller->m_OnSteep = false;
        controller->m_Contact = false;
        controller->m_CoyoteTimer = 0.0f;
        controller->m_GroundNormal = glm::vec2{0.0f, -1.0f};
        controller->m_Velocity = glm::vec2{0.0f, 0.0f};
        controller->m_GroundProbe = CharacterController2D::ProbeDebug{};
        controller->m_StepProbe = CharacterController2D::ProbeDebug{};

        GS_LOG_INFO("PhysicsSystem2D: 创建角色物理体 '{}'（shape=capsule，radius={:.2f}，"
                    "height={:.2f}，layer=0x{:08X}，mask=0x{:08X}）",
                    entity->name, binding.radius, binding.height, binding.layer, binding.mask);
    }
}

void PhysicsSystem2D::ReconcileCharacters(Scene& scene) {
    if (m_World == nullptr) {
        return;
    }
    const auto warnOnce = [this](u64 key, u8 bit) {
        u8& flags = m_CharacterWarnings[key];
        if ((flags & bit) != 0) {
            return false;
        }
        flags |= bit;
        return true;
    };
    for (auto it = m_Characters.begin(); it != m_Characters.end();) {
        const u64 entityKey = it->first;
        CharacterBinding& binding = it->second;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            ++it;
            continue;
        }
        CharacterController2D* controller = entity->Get<CharacterController2D>();
        if (controller == nullptr) {
            ++it; // 交由下一轮 PruneCharacters 回收
            continue;
        }
        binding.controller = controller;
        binding.name = entity->name;
        if (!controller->ValidateParams()) {
            if (warnOnce(entityKey, 0x02u)) {
                GS_LOG_WARN("CharacterController2D: 实体 '{}' 运行期参数非法，已回收角色物理体",
                            entity->name);
            }
            DestroyCharacterBody(binding);
            it = m_Characters.erase(it);
            continue;
        }
        const bool shapeChanged = binding.radius != controller->radius ||
                                  binding.height != controller->height ||
                                  binding.layer != controller->layer ||
                                  binding.mask != controller->mask;
        if (!shapeChanged) {
            ++it;
            continue;
        }
        const BodyState2D oldState = m_World->GetState(binding.body);
        const glm::vec2 oldPosition = oldState.position;
        const glm::vec2 oldVelocity = oldState.linearVelocity;
        DestroyCharacterBody(binding);
        binding.radius = controller->radius;
        binding.height = controller->height;
        binding.layer = controller->layer;
        binding.mask = controller->mask;
        const BodyHandle body = CreateCharacterBody(binding, oldPosition, oldVelocity);
        if (body.IsNull()) {
            if (warnOnce(entityKey, 0x04u)) {
                GS_LOG_WARN("CharacterController2D: 实体 '{}' 重建角色物理体失败，已回收",
                            entity->name);
            }
            m_Characters.erase(it);
            continue;
        }
        binding.body = body;
        binding.worldPosition = m_World->GetState(body).position;
        m_BodyToEntity[PackHandle(body)] = entityKey;
        GS_LOG_INFO("CharacterController2D: 重建实体 '{}' 角色物理体（radius={:.2f}，height={:.2f}，"
                    "layer=0x{:08X}，mask=0x{:08X}）",
                    entity->name, binding.radius, binding.height, binding.layer, binding.mask);
        ++it;
    }
}

void PhysicsSystem2D::SyncCharacterTransformsFromScene(Scene& scene) {
    for (auto& [key, binding] : m_Characters) {
        (void)key;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            continue;
        }
        const glm::vec2 worldPosition = entity->transform.WorldPosition();
        if (glm::length(worldPosition - binding.worldPosition) <= 1.0e-3f) {
            continue;
        }
        m_World->SetTransform(binding.body, worldPosition, 0.0f);
        binding.worldPosition = worldPosition;
        binding.trackValid = false;
        binding.jumpAscent = false;
        if (binding.controller != nullptr) {
            binding.controller->m_Grounded = false;
            binding.controller->m_OnSteep = false;
            binding.controller->m_Contact = false;
            binding.controller->m_CoyoteTimer = 0.0f;
        }
    }
}

void PhysicsSystem2D::SimulateCharacters(float fixedDt) {
    for (auto& [key, binding] : m_Characters) {
        (void)key;
        if (binding.controller == nullptr) {
            continue;
        }
        SimulateCharacter(binding, *binding.controller, fixedDt);
    }
}

void PhysicsSystem2D::SimulateCharacter(CharacterBinding& binding,
                                        CharacterController2D& controller, float fixedDt) {
    const float radius = controller.radius;
    const float halfSegment = std::max(controller.height * 0.5f - radius, 0.0f);
    const float halfHeight = halfSegment + radius;
    const float slopeRadians = controller.maxSlopeAngle * kPi / 180.0f;
    const float cosLimit = std::cos(slopeRadians);
    const u32 queryMask = controller.mask & ~controller.layer;
    const ShapeDesc2D capsuleQuery = MakeCapsuleQuery(controller);

    BodyState2D state = m_World->GetState(binding.body);
    glm::vec2 pos = state.position;

    // 把平台本步位移叠加到角色位置；若会撞到平台以外的静态/动态体，则退化为
    // 仅保留未被挡住的轴，避免把角色挤穿墙体或障碍。
    const auto applyPlatformCarry = [&](const glm::vec2& delta) {
        if (!std::isfinite(delta.x) || !std::isfinite(delta.y) ||
            glm::length(delta) <= kProbeRangeEpsilonPx) {
            return;
        }
        const auto blockedByOther = [&](const glm::vec2& candidate) {
            HitInfo2D hits[16];
            const usize count = m_World->Overlap(capsuleQuery, candidate, 0.0f,
                                                 queryMask, hits, 16);
            for (usize i = 0; i < count; ++i) {
                if (!IsTriggerHit(hits[i]) && hits[i].body != binding.trackBody) {
                    return true;
                }
            }
            return false;
        };
        glm::vec2 candidate = pos + delta;
        if (blockedByOther(candidate)) {
            const glm::vec2 candidateX{pos.x + delta.x, pos.y};
            const glm::vec2 candidateY{pos.x, pos.y + delta.y};
            candidate = pos;
            if (!blockedByOther(candidateX)) {
                candidate = candidateX;
            }
            const glm::vec2 candidateYFromX{candidate.x, pos.y + delta.y};
            if (!blockedByOther(candidateYFromX)) {
                candidate = candidateYFromX;
            }
        }
        if (glm::length(candidate - pos) > kProbeRangeEpsilonPx) {
            pos = candidate;
            m_World->SetTransform(binding.body, pos, 0.0f);
            state.position = pos;
        }
    };

    // 动态平台搭载：把上一步脚下命中体在本固定步内的位移叠加到角色位置。
    if (binding.trackValid) {
        const bool trackedExists =
            m_BodyToEntity.find(PackHandle(binding.trackBody)) != m_BodyToEntity.end();
        if (!trackedExists) {
            binding.trackValid = false;
        } else {
            const BodyState2D platformState = m_World->GetState(binding.trackBody);
            // kinematic 平台经 SetKinematicTarget 写入本步速度，该速度会在随后的
            // world Step 中兑现；按速度 × fixedDt 同步搬运，角色与平台同一步到位。
            glm::vec2 delta = platformState.linearVelocity * fixedDt;
            if (glm::length(delta) <= kProbeRangeEpsilonPx) {
                delta = platformState.position - binding.trackPos;
            }
            binding.trackPos = platformState.position;
            applyPlatformCarry(delta);
        }
    }

    if (binding.jumpAscent && state.linearVelocity.y >= 0.0f) {
        binding.jumpAscent = false;
    }
    const bool prevGrounded = controller.m_Grounded;
    const bool prevSteep = controller.m_OnSteep;

    // 地面探测：从胶囊几何中心向下发射线，按命中面法线求胶囊到面的垂直间隙，
    // 容差 skinWidth；射线长度由 maxSlopeAngle 反推（不拍脑袋放大探测距离）。
    const float groundRange =
        halfSegment + (radius + controller.skinWidth) /
                          std::cos(kMaxGroundProbeSlopeAngleDeg * kPi / 180.0f) +
        kProbeRangeEpsilonPx;
    const Ray2D groundRay{pos, glm::vec2{0.0f, 1.0f}};
    HitInfo2D groundHit;
    const bool groundRayHit =
        RaycastIgnoringTriggers(groundRay, groundRange, queryMask, groundHit);
    controller.m_GroundProbe.active = true;
    controller.m_GroundProbe.from = pos;
    controller.m_GroundProbe.to = pos + glm::vec2{0.0f, groundRange};
    controller.m_GroundProbe.hit = groundRayHit;
    controller.m_GroundProbe.point = groundRayHit ? groundHit.point : glm::vec2{0.0f, 0.0f};
    controller.m_GroundProbe.normal = groundRayHit ? groundHit.normal : glm::vec2{0.0f, 0.0f};

    bool contact = false;
    bool grounded = false;
    bool onSteep = false;
    glm::vec2 groundNormal{0.0f, -1.0f};
    if (groundRayHit && !binding.jumpAscent) {
        glm::vec2 n{0.0f, 0.0f};
        if (NormalizeSafe(groundHit.normal, n) && n.y < -kUpNormalEpsilon) {
            const float support = halfSegment * (-n.y) + radius;
            const float clearance = glm::dot(pos - groundHit.point, n) - support;
            if (clearance <= controller.skinWidth + kClearanceEpsilonPx) {
                contact = true;
                groundNormal = n;
                grounded = IsWalkableNormal(n, cosLimit);
                onSteep = !grounded;
            }
        }
    }
    if (contact) {
        controller.m_CoyoteTimer = controller.coyoteTime;
    } else {
        controller.m_CoyoteTimer = std::max(0.0f, controller.m_CoyoteTimer - fixedDt);
    }

    const float input = std::clamp(controller.m_MoveInput, -1.0f, 1.0f);
    const float gravityMagnitude = std::fabs(m_Settings.gravity.y);
    bool jumped = false;
    float jumpSpeed = 0.0f;
    if (controller.m_JumpRequested && (grounded || onSteep || controller.m_CoyoteTimer > 0.0f)) {
        jumpSpeed = std::sqrt(2.0f * gravityMagnitude * controller.jumpHeight);
        jumped = true;
        binding.jumpAscent = true;
        controller.m_CoyoteTimer = 0.0f;
        grounded = false;
        onSteep = false;
        contact = false;
        if (!binding.name.empty()) {
            GS_LOG_INFO("CharacterController2D '{}': 跳跃（vy={:.1f}，jumpHeight={:.1f}，"
                        "prevGrounded={}，prevSteep={}）",
                        binding.name, -jumpSpeed, controller.jumpHeight,
                        prevGrounded ? "true" : "false", prevSteep ? "true" : "false");
        }
    }
    controller.m_JumpRequested = false;

    // 记录/更新脚下命中体（供后续固定步叠加其位移）；首次建立搭载时，
    // 平台本步即将发生的位移也要在同一固定步内叠加，消除一帧拖拽偏差。
    if (contact && !jumped) {
        if (!(binding.trackValid && binding.trackBody == groundHit.body)) {
            const BodyState2D platformState = m_World->GetState(groundHit.body);
            binding.trackBody = groundHit.body;
            binding.trackPos = platformState.position;
            binding.trackValid = true;
            applyPlatformCarry(platformState.linearVelocity * fixedDt);
        }
    } else {
        binding.trackValid = false;
    }

    glm::vec2 appliedVelocity{0.0f, 0.0f};
    const glm::vec2 gravity = m_Settings.gravity;
    if (jumped) {
        glm::vec2 velocity = state.linearVelocity;
        if (std::fabs(input) > kInputEpsilon) {
            velocity.x =
                input * controller.moveSpeed * std::clamp(controller.airControl, 0.0f, 1.0f);
        }
        velocity.y = -jumpSpeed;
        m_World->SetLinearVelocity(binding.body, velocity);
        appliedVelocity = velocity;
    } else if (grounded) {
        // 台阶前置探测：贴地横向射线发现非坡面障碍 → 抬到 stepHeight 以上确认不撞高墙 →
        // 向下射线取台阶顶面 → 胶囊在台面内侧上方垂直间隙检查无阻挡后才落位。
        if (controller.stepHeight > 0.0f && std::fabs(input) > kInputEpsilon) {
            const float dir = input > 0.0f ? 1.0f : -1.0f;
            const float horizontalMove = std::fabs(input) * controller.moveSpeed * fixedDt;
            const float reach = radius + horizontalMove + controller.skinWidth;
            const float bottomY = pos.y + halfHeight;
            const float lowRayY = bottomY - controller.skinWidth;
            const Ray2D lowRay{glm::vec2{pos.x, lowRayY}, glm::vec2{dir, 0.0f}};
            HitInfo2D lowHit;
            const bool lowHitAny =
                RaycastIgnoringTriggers(lowRay, reach, queryMask, lowHit);
            controller.m_StepProbe.active = true;
            controller.m_StepProbe.from = lowRay.origin;
            controller.m_StepProbe.to = lowRay.origin + glm::vec2{dir * reach, 0.0f};
            controller.m_StepProbe.hit = lowHitAny;
            controller.m_StepProbe.point = lowHitAny ? lowHit.point : glm::vec2{0.0f, 0.0f};
            controller.m_StepProbe.normal = lowHitAny ? lowHit.normal : glm::vec2{0.0f, 0.0f};

            bool obstacle = false;
            glm::vec2 lowNormal{0.0f, 0.0f};
            if (lowHitAny && NormalizeSafe(lowHit.normal, lowNormal)) {
                obstacle = !IsWalkableNormal(lowNormal, cosLimit);
            }
            if (obstacle) {
                const float liftedBottomY =
                    bottomY - controller.stepHeight - controller.skinWidth;
                const Ray2D highRay{glm::vec2{pos.x, liftedBottomY}, glm::vec2{dir, 0.0f}};
                HitInfo2D highHit;
                const bool highBlocked =
                    RaycastIgnoringTriggers(highRay, reach, queryMask, highHit);
                if (!highBlocked) {
                    const float riserX = lowHit.point.x;
                    const float topProbeX = riserX + dir * controller.skinWidth;
                    const float topStartY =
                        bottomY - controller.stepHeight - controller.skinWidth;
                    const float topRange = controller.stepHeight +
                                           2.0f * controller.skinWidth + kProbeRangeEpsilonPx;
                    const Ray2D topRay{glm::vec2{topProbeX, topStartY},
                                       glm::vec2{0.0f, 1.0f}};
                    HitInfo2D topHit;
                    glm::vec2 topNormal{0.0f, 0.0f};
                    if (RaycastIgnoringTriggers(topRay, topRange, queryMask, topHit) &&
                        NormalizeSafe(topHit.normal, topNormal) &&
                        IsWalkableNormal(topNormal, cosLimit)) {
                        const float raise = bottomY - topHit.point.y;
                        if (raise > controller.skinWidth) {
                            const float inset = controller.skinWidth * kStepEdgeInsetScale;
                            const glm::vec2 candidate{riserX + dir * inset,
                                                      topHit.point.y - halfHeight};
                            const glm::vec2 testCenter{candidate.x,
                                                       candidate.y - controller.skinWidth};
                            if (CountSolidOverlaps(capsuleQuery, testCenter, 0.0f,
                                                   queryMask) == 0) {
                                pos = candidate;
                                m_World->SetTransform(binding.body, pos, 0.0f);
                                state.position = pos;
                                groundNormal = topNormal;
                                if (!binding.name.empty()) {
                                    GS_LOG_INFO("CharacterController2D '{}': 台阶抬升"
                                                "（raise={:.2f}px，pos=({:.1f}, {:.1f})）",
                                                binding.name, raise, pos.x, pos.y);
                                }
                            }
                        }
                    }
                }
            }
        } else {
            controller.m_StepProbe.active = false;
        }

        glm::vec2 tangent{-groundNormal.y, groundNormal.x};
        glm::vec2 normalizedTangent{0.0f, 0.0f};
        if (NormalizeSafe(tangent, normalizedTangent) &&
            normalizedTangent.x > kTangentEpsilon) {
            tangent = normalizedTangent;
        } else {
            tangent = glm::vec2{1.0f, 0.0f};
        }
        // 目标速度沿坡面切向，且水平分量恒为 input * moveSpeed（30° 坡移动不减速）；
        // 重力不交给后端积分，静止时切向速度精确为 0。
        const glm::vec2 desired = tangent * (input * controller.moveSpeed / tangent.x);
        m_World->SetLinearVelocity(binding.body, desired);
        appliedVelocity = desired;
    } else {
        glm::vec2 velocity = state.linearVelocity + gravity * fixedDt;
        if (std::fabs(input) > kInputEpsilon) {
            velocity.x =
                input * controller.moveSpeed * std::clamp(controller.airControl, 0.0f, 1.0f);
        }
        m_World->SetLinearVelocity(binding.body, velocity);
        appliedVelocity = velocity;
    }

    if (!jumped && grounded && !prevGrounded && binding.hasSimulated &&
        !binding.jumpAscent && !binding.name.empty()) {
        GS_LOG_INFO("CharacterController2D '{}': 落地（vy={:.1f}，pos=({:.1f}, {:.1f})）",
                    binding.name, state.linearVelocity.y, pos.x, pos.y);
    }

    controller.m_Grounded = grounded;
    controller.m_OnSteep = onSteep;
    controller.m_Contact = contact;
    controller.m_GroundNormal = groundNormal;
    controller.m_Velocity = appliedVelocity;
    binding.hasSimulated = true;
}

void PhysicsSystem2D::WriteBackCharacterTransforms(Scene& scene) {
    for (auto& [key, binding] : m_Characters) {
        (void)key;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            continue;
        }
        const BodyState2D state = m_World->GetState(binding.body);
        if (binding.controller != nullptr) {
            binding.controller->m_Velocity = state.linearVelocity;
        }
        if (glm::length(state.position - binding.worldPosition) <= 1.0e-3f) {
            continue;
        }
        Transform& transform = entity->transform;
        if (transform.IsRoot()) {
            const glm::vec3 local = transform.GetLocalPosition();
            transform.SetLocalPosition(
                glm::vec3{state.position.x, state.position.y, local.z});
        } else {
            Transform* parent = transform.GetParent();
            const glm::mat4 inverseParent = glm::inverse(parent->WorldMatrix());
            const glm::vec3 currentWorld = transform.WorldPosition3D();
            const glm::vec4 local =
                inverseParent * glm::vec4{state.position.x, state.position.y,
                                          currentWorld.z, 1.0f};
            transform.SetLocalPosition(glm::vec3{local.x, local.y, local.z});
        }
        binding.worldPosition = state.position;
    }
}

bool PhysicsSystem2D::TryGetBodyPose(Handle entity, glm::vec2& outPosition,
                                    float& outRadians) const {
    if (m_World == nullptr) {
        return false;
    }
    const auto it = m_Bindings.find(PackHandle(entity));
    if (it == m_Bindings.end()) {
        return false;
    }
    const BodyState2D state = m_World->GetState(it->second.body);
    outPosition = state.position;
    outRadians = state.radians;
    return true;
}

bool PhysicsSystem2D::TryGetCharacterPose(Handle entity, glm::vec2& outCenter) const {
    if (m_World == nullptr) {
        return false;
    }
    const auto it = m_Characters.find(PackHandle(entity));
    if (it == m_Characters.end()) {
        return false;
    }
    outCenter = m_World->GetState(it->second.body).position;
    return true;
}

bool PhysicsSystem2D::SetGravity(const glm::vec2& gravity) {
    if (!std::isfinite(gravity.x) || !std::isfinite(gravity.y)) {
        GS_LOG_WARN("PhysicsSystem2D: SetGravity 含非有限值，已忽略");
        return false;
    }
    m_Settings.gravity = gravity;
    if (m_World != nullptr) {
        m_World->SetGravity(gravity);
    }
    return true;
}

std::string PhysicsSystem2D::DumpBindings(const Scene& scene) const {
    struct Row {
        u32 index = 0;
        u32 generation = 0;
        std::string line;
    };
    std::vector<Row> rows;
    rows.reserve(m_Bindings.size() + m_Characters.size() + 4);
    usize unbound = 0;

    for (const auto& [key, binding] : m_Bindings) {
        (void)key;
        const Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            rows.push_back({binding.entity.index, binding.entity.generation,
                            std::format("[2D] #{} '?' body=#{} shapes={} STALE",
                                        binding.entity.index, binding.body.index,
                                        binding.shapes.size())});
            continue;
        }
        const Collider2D* collider = entity->Get<Collider2D>();
        const usize expected = collider != nullptr ? collider->ToShapeDescs2D().size() : 0;
        const char* shapeName =
            collider != nullptr ? Collider2D::ShapeName(collider->shape) : "none";
        rows.push_back(
            {entity->id.index, entity->id.generation,
             std::format("[2D] #{} '{}' active={} collider={} body=#{} shapes={}/{} {}",
                         entity->id.index, entity->name, entity->active ? 1 : 0, shapeName,
                         binding.body.index, binding.shapes.size(), expected,
                         binding.shapes.size() == expected ? "OK" : "MISMATCH")});
    }
    for (const auto& [key, binding] : m_Characters) {
        (void)key;
        const Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            rows.push_back({binding.entity.index, binding.entity.generation,
                            std::format("[2D-CHAR] #{} '?' body=#{} STALE",
                                        binding.entity.index, binding.body.index)});
            continue;
        }
        rows.push_back(
            {entity->id.index, entity->id.generation,
             std::format("[2D-CHAR] #{} '{}' active={} body=#{} r={:.2f} h={:.2f} OK",
                         entity->id.index, entity->name, entity->active ? 1 : 0,
                         binding.body.index, binding.radius, binding.height)});
    }
    scene.ForEachEntity([&](const Entity& entity) {
        if (!entity.active || entity.id.IsNull() || entity.Get<Collider2D>() == nullptr ||
            entity.Has<gui::UILayout>()) {
            return;
        }
        const u64 entityKey = PackHandle(entity.id);
        if (m_Bindings.find(entityKey) != m_Bindings.end() ||
            m_Characters.find(entityKey) != m_Characters.end()) {
            return;
        }
        ++unbound;
        rows.push_back(
            {entity.id.index, entity.id.generation,
             std::format("[2D-UNBOUND] #{} '{}' active=1 (尚无物理体)",
                         entity.id.index, entity.name)});
    });
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.index != b.index) {
            return a.index < b.index;
        }
        if (a.generation != b.generation) {
            return a.generation < b.generation;
        }
        return a.line < b.line;
    });
    std::string out = std::format(
        "PhysicsSystem2D: 绑定={} 角色={} 未绑定={} gravity=({:.2f}, {:.2f})\n",
        m_Bindings.size(), m_Characters.size(), unbound, m_Settings.gravity.x,
        m_Settings.gravity.y);
    for (const Row& row : rows) {
        out += row.line;
        out.push_back('\n');
    }
    return out;
}

} // namespace gs
