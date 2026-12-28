#include "framework/physics/PhysicsSystem3D.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_inverse.hpp>

#include "core/Assert.h"
#include "core/Event.h"
#include "core/Log.h"
#include "core/Profiler.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/physics/CharacterController3D.h"
#include "framework/physics/Collider3D.h"
#include "framework/physics/Rigidbody3D.h"
#include "framework/gui/UILayout.h"
#include "physics/CharacterBridge3D.h"
#include "physics/IPhysicsWorld3D.h"

namespace gs {
namespace {

constexpr float kPositionSyncThreshold = 1.0e-3f;
constexpr float kRotationComponentSyncThreshold = 1.0e-5f;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kProbeRangeEpsilon = 1.0e-3f;
constexpr float kSlopeCosEpsilon = 1.0e-4f;
constexpr float kUpNormalEpsilon = 1.0e-4f;
constexpr float kInputEpsilon = 1.0e-5f;
// 台阶抬升只对近竖直障碍（竖板/棱边）生效；陡坡斜面（法线朝上分量更大）不得被抬脚逻辑攀爬
constexpr float kStepObstacleMaxUpNormal = 0.40f;

u64 PackHandle(Handle handle) noexcept {
    return (static_cast<u64>(handle.generation) << 32) | static_cast<u64>(handle.index);
}

Handle UnpackHandle(u64 packed) noexcept {
    return Handle{static_cast<u32>(packed & 0xFFFFFFFFull),
                  static_cast<u32>(packed >> 32)};
}

BodyType ToBodyType(Rigidbody3D::Type type) noexcept {
    switch (type) {
        case Rigidbody3D::Type::Static:
            return BodyType::Static;
        case Rigidbody3D::Type::Dynamic:
            return BodyType::Dynamic;
        case Rigidbody3D::Type::Kinematic:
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

const char* ShapeBuildNote(ShapeType3D type) noexcept {
    switch (type) {
        case ShapeType3D::Mesh:
            return "（mesh 以凸包近似建形状）";
        case ShapeType3D::ConcaveMesh:
            return "（concave_mesh 凹三角网格）";
        default:
            return "";
    }
}

glm::quat NormalizeOrIdentity(const glm::quat& value) noexcept {
    const float lengthSquared = glm::dot(value, value);
    if (!(lengthSquared > 1.0e-12f) || !std::isfinite(lengthSquared)) {
        return glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    return value / std::sqrt(lengthSquared);
}

bool QuatDiffers(const glm::quat& a, const glm::quat& b) noexcept {
    const glm::quat qa = NormalizeOrIdentity(a);
    glm::quat qb = NormalizeOrIdentity(b);
    if (glm::dot(qa, qb) < 0.0f) {
        qb = -qb; // q 与 -q 表示同一旋转
    }
    const float dx = std::fabs(qa.x - qb.x);
    const float dy = std::fabs(qa.y - qb.y);
    const float dz = std::fabs(qa.z - qb.z);
    const float dw = std::fabs(qa.w - qb.w);
    return std::max(std::max(dx, dy), std::max(dz, dw)) > kRotationComponentSyncThreshold;
}

glm::quat ComputeWorldRotation(const Transform& transform) noexcept {
    const Transform* chain[64];
    usize count = 0;
    const Transform* current = &transform;
    while (current != nullptr && count < 64) {
        chain[count++] = current;
        current = current->GetParent();
    }
    glm::quat result{1.0f, 0.0f, 0.0f, 0.0f};
    for (usize i = count; i > 0; --i) {
        result = result * chain[i - 1]->GetLocalQuat();
    }
    return NormalizeOrIdentity(result);
}

bool NormalizeSafe3D(const glm::vec3& value, glm::vec3& out) noexcept {
    const float length = glm::length(value);
    if (!std::isfinite(length) || !(length > 1.0e-6f)) {
        return false;
    }
    out = value / length;
    return true;
}

// 3D 可行走坡面法线：朝上（Y 向上，n.y > 0）且与竖直方向夹角不超过 slopeLimit。
bool IsWalkableNormal3D(const glm::vec3& normal, float cosLimit) noexcept {
    return normal.y > kUpNormalEpsilon && normal.y >= cosLimit - kSlopeCosEpsilon;
}

} // namespace

PhysicsSystem3D::PhysicsSystem3D(IPhysicsWorld3D* world, const PhysicsSettings3D& settings,
                                 ICharacterBridge3D* characterBridge) noexcept
    : m_World(world), m_Settings(settings), m_CharacterBridge(characterBridge) {}

PhysicsSystem3D::~PhysicsSystem3D() {
    if (m_CharacterBridge != nullptr) {
        for (auto& [key, binding] : m_Characters) {
            (void)key;
            DestroyCharacterBody(binding, false);
        }
    }
    if (m_World != nullptr) {
        for (auto& [key, binding] : m_Bindings) {
            (void)key;
            m_World->DestroyBody(binding.body);
        }
    }
    m_Characters.clear();
    m_Bindings.clear();
    m_BodyToEntity.clear();
    m_Rejected.clear();
    m_CharacterWarnings.clear();
}

PhysicsSystem3D::BodyParams PhysicsSystem3D::MakeParams(
    const Rigidbody3D* rigidbody) noexcept {
    BodyParams params;
    if (rigidbody == nullptr) {
        params.type = BodyType::Static;
        return params;
    }
    params.type = ToBodyType(rigidbody->type);
    params.gravityScale = rigidbody->gravityScale;
    params.linearDamping = rigidbody->linearDamping;
    params.angularDamping = rigidbody->angularDamping;
    params.allowSleep = rigidbody->allowSleep;
    return params;
}

bool PhysicsSystem3D::SameParams(const BodyParams& a, const BodyParams& b) noexcept {
    return a.type == b.type && a.gravityScale == b.gravityScale &&
           a.linearDamping == b.linearDamping && a.angularDamping == b.angularDamping &&
           a.allowSleep == b.allowSleep;
}

PhysicsSystem3D::ShapeBinding PhysicsSystem3D::MakeShapeBinding(ShapeId shape,
                                                                const ShapeDesc3D& desc) {
    ShapeBinding binding;
    binding.shape = shape;
    binding.desc = desc;
    binding.desc.meshVertices = nullptr;
    binding.desc.meshIndices = nullptr;
    if (IsTriangleMeshShape(desc.type) && desc.meshVertices != nullptr &&
        desc.meshIndices != nullptr) {
        binding.meshVertices.assign(desc.meshVertices, desc.meshVertices + desc.meshVertexCount);
        binding.meshIndices.assign(desc.meshIndices,
                                   desc.meshIndices +
                                       static_cast<size_t>(desc.meshTriangleCount) * 3);
        binding.desc.meshVertexCount = static_cast<u32>(binding.meshVertices.size());
        binding.desc.meshTriangleCount = static_cast<u32>(binding.meshIndices.size() / 3);
    } else {
        binding.desc.meshVertexCount = 0;
        binding.desc.meshTriangleCount = 0;
    }
    return binding;
}

bool PhysicsSystem3D::SameShapeBinding(const ShapeBinding& stored,
                                       const ShapeDesc3D& current) noexcept {
    const ShapeDesc3D& a = stored.desc;
    if (a.type != current.type || a.halfExtents.x != current.halfExtents.x ||
        a.halfExtents.y != current.halfExtents.y || a.halfExtents.z != current.halfExtents.z ||
        a.radius != current.radius || a.height != current.height ||
        a.planeNormal.x != current.planeNormal.x || a.planeNormal.y != current.planeNormal.y ||
        a.planeNormal.z != current.planeNormal.z || a.planeDistance != current.planeDistance ||
        a.offset.x != current.offset.x || a.offset.y != current.offset.y ||
        a.offset.z != current.offset.z || a.density != current.density ||
        a.friction != current.friction || a.restitution != current.restitution ||
        a.isTrigger != current.isTrigger || a.filter.layer != current.filter.layer ||
        a.filter.mask != current.filter.mask) {
        return false;
    }
    if (QuatDiffers(a.rotation, current.rotation)) {
        return false;
    }
    if (!IsTriangleMeshShape(current.type)) {
        return stored.meshVertices.empty() && stored.meshIndices.empty();
    }
    if (current.meshVertices == nullptr || current.meshIndices == nullptr) {
        return false;
    }
    if (stored.meshVertices.size() != static_cast<size_t>(current.meshVertexCount) ||
        stored.meshIndices.size() != static_cast<size_t>(current.meshTriangleCount) * 3) {
        return false;
    }
    for (size_t i = 0; i < stored.meshVertices.size(); ++i) {
        const glm::vec3& lhs = stored.meshVertices[i];
        const glm::vec3& rhs = current.meshVertices[i];
        if (lhs.x != rhs.x || lhs.y != rhs.y || lhs.z != rhs.z) {
            return false;
        }
    }
    for (size_t i = 0; i < stored.meshIndices.size(); ++i) {
        if (stored.meshIndices[i] != current.meshIndices[i]) {
            return false;
        }
    }
    return true;
}

u64 PhysicsSystem3D::RejectionSignature(BodyType bodyType, ShapeType3D shapeType) noexcept {
    return (static_cast<u64>(bodyType) << 32) | static_cast<u64>(shapeType);
}

bool PhysicsSystem3D::RejectShapeIfNeeded(const Entity& entity, const ShapeDesc3D& desc,
                                          BodyType bodyType, u64 entityKey) {
    const bool valid = ValidateShapeDesc3D(desc);
    if (valid && IsShapeCompatibleWithBody(desc.type, bodyType)) {
        m_Rejected.erase(entityKey);
        return false;
    }
    const u64 signature =
        RejectionSignature(bodyType, desc.type) | (valid ? 0ull : (1ull << 63));
    const auto existing = m_Rejected.find(entityKey);
    if (existing != m_Rejected.end() && existing->second == signature) {
        return true;
    }
    m_Rejected[entityKey] = signature;
    if (!valid) {
        GS_LOG_WARN("PhysicsSystem3D: 实体 '{}' 的形状 '{}' 数据非法（尺寸/半径/高度/平面法线/"
                    "mesh 顶点与索引须合法），跳过物理体创建",
                    entity.name, Collider3D::ShapeName(desc.type));
    } else if (desc.type == ShapeType3D::Plane) {
        GS_LOG_WARN("PhysicsSystem3D: 实体 '{}' 的形状 'plane' 仅支持 static 刚体（当前 type={}），"
                    "跳过物理体创建",
                    entity.name, BodyTypeName(bodyType));
    } else if (desc.type == ShapeType3D::ConcaveMesh) {
        GS_LOG_WARN("PhysicsSystem3D: 实体 '{}' 的形状 'concave_mesh' 仅支持 static 刚体"
                    "（当前 type={}），跳过物理体创建",
                    entity.name, BodyTypeName(bodyType));
    } else if (desc.type == ShapeType3D::Mesh) {
        GS_LOG_WARN("PhysicsSystem3D: 实体 '{}' 的形状 'mesh' 仅支持 static/kinematic 刚体"
                    "（不支持 dynamic；当前 type={}），跳过物理体创建",
                    entity.name, BodyTypeName(bodyType));
    } else {
        GS_LOG_WARN("PhysicsSystem3D: 实体 '{}' 的形状 '{}' 与刚体类型不兼容（当前 type={}），"
                    "跳过物理体创建",
                    entity.name, Collider3D::ShapeName(desc.type), BodyTypeName(bodyType));
    }
    return true;
}

void PhysicsSystem3D::PreStep(Scene& scene) {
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

void PhysicsSystem3D::Step(float deltaSeconds) {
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
            GS_LOG_WARN("PhysicsSystem3D: 帧间隔过大，累加器已钳制到 {} 个固定步（{} s）",
                        maxSubSteps, maxAccumulator);
        }
        m_Accumulator = maxAccumulator;
    } else {
        m_Accumulator = sum;
    }

    // 帧首把 Move(delta) 的位移意图按本帧实际执行的固定步数折算成速度，
    // 保证 30/60fps 下相同帧位移对应相同物理速度；若本帧无固定步则保留意图到下一帧。
    int plannedSteps = 0;
    {
        float probe = m_Accumulator;
        while (probe >= fixedDt && plannedSteps < maxSubSteps) {
            probe -= fixedDt;
            ++plannedSteps;
        }
    }
    if (plannedSteps > 0) {
        const float totalDt = fixedDt * static_cast<float>(plannedSteps);
        for (auto& [key, binding] : m_Characters) {
            (void)key;
            if (binding.controller == nullptr) {
                binding.moveVelocity = glm::vec3{0.0f, 0.0f, 0.0f};
                continue;
            }
            CharacterController3D& controller = *binding.controller;
            const glm::vec3 pending = controller.m_PendingMove;
            controller.m_PendingMove = glm::vec3{0.0f, 0.0f, 0.0f};
            glm::vec3 velocity{pending.x / totalDt, 0.0f, pending.z / totalDt};
            if (!std::isfinite(velocity.x) || !std::isfinite(velocity.z)) {
                velocity = glm::vec3{0.0f, 0.0f, 0.0f};
            }
            const float speed = glm::length(velocity);
            const float maxSpeed = std::max(controller.moveSpeed, 0.0f);
            if (std::isfinite(speed) && speed > maxSpeed && speed > kInputEpsilon) {
                velocity *= maxSpeed / speed;
            }
            binding.moveVelocity = velocity;
        }
    }

    int steps = 0;
    while (m_Accumulator >= fixedDt && steps < maxSubSteps) {
        SimulateCharacters(fixedDt);
        m_World->Step(fixedDt);
        PostSimulateCharacters(fixedDt);
        m_Accumulator -= fixedDt;
        ++steps;
    }
    if (m_Accumulator < 0.0f) {
        m_Accumulator = 0.0f;
    }
}

void PhysicsSystem3D::PostStep(Scene& scene) {
    if (m_World == nullptr) {
        return;
    }
    ForwardEvents(scene);
    WriteBackTransforms(scene);
    WriteBackCharacterTransforms(scene);
}

void PhysicsSystem3D::PruneBindings(Scene& scene) {
    for (auto it = m_Bindings.begin(); it != m_Bindings.end();) {
        const Binding& binding = it->second;
        Entity* entity = scene.Find(binding.entity);
        const bool stillValid = entity != nullptr && entity->active &&
                                entity->Get<Collider3D>() != nullptr;
        if (stillValid) {
            ++it;
            continue;
        }
        m_World->DestroyBody(binding.body);
        m_BodyToEntity.erase(PackHandle(binding.body));
        it = m_Bindings.erase(it);
    }
    for (auto it = m_Rejected.begin(); it != m_Rejected.end();) {
        Entity* entity = scene.Find(UnpackHandle(it->first));
        if (entity == nullptr || !entity->active || entity->Get<Collider3D>() == nullptr) {
            it = m_Rejected.erase(it);
        } else {
            ++it;
        }
    }
}

void PhysicsSystem3D::DiscoverBindings(Scene& scene) {
    std::vector<Entity*> candidates;
    scene.ForEachEntity([&candidates](Entity& entity) {
        if (!entity.active || entity.id.IsNull()) {
            return;
        }
        if (entity.Get<Collider3D>() == nullptr) {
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

        const Collider3D* collider = entity->Get<Collider3D>();
        const Rigidbody3D* rigidbody = entity->Get<Rigidbody3D>();
        const BodyParams params = MakeParams(rigidbody);
        const ShapeDesc3D desc = collider->ToShapeDesc3D();
        const u64 rejectSignature =
            RejectionSignature(params.type, desc.type) |
            (ValidateShapeDesc3D(desc) ? 0ull : (1ull << 63));
        if (const auto rejected = m_Rejected.find(entityKey);
            rejected != m_Rejected.end() && rejected->second == rejectSignature) {
            continue;
        }
        if (RejectShapeIfNeeded(*entity, desc, params.type, entityKey)) {
            continue;
        }

        BodyDesc3D bodyDesc;
        bodyDesc.type = params.type;
        bodyDesc.position = entity->transform.WorldPosition3D();
        bodyDesc.rotation = ComputeWorldRotation(entity->transform);
        bodyDesc.gravityScale = params.gravityScale;
        bodyDesc.linearDamping = params.linearDamping;
        bodyDesc.angularDamping = params.angularDamping;
        bodyDesc.allowSleep = params.allowSleep;

        const BodyHandle body = m_World->CreateBody(bodyDesc);
        if (body.IsNull()) {
            GS_LOG_WARN("PhysicsSystem3D: 为实体 '{}' 创建物理体失败，已跳过", entity->name);
            continue;
        }

        const ShapeId shape = m_World->AddShape(body, desc);
        if (shape.IsNull()) {
            GS_LOG_WARN("PhysicsSystem3D: 为实体 '{}' 添加碰撞形状失败（形状 '{}' 构建被后端拒绝），"
                        "回收刚体并暂停重试直至形状或刚体类型变更",
                        entity->name, Collider3D::ShapeName(desc.type));
            m_World->DestroyBody(body);
            m_Rejected[entityKey] = rejectSignature;
            continue;
        }

        Binding binding;
        binding.entity = entity->id;
        binding.body = body;
        binding.shapes.push_back(MakeShapeBinding(shape, desc));
        binding.params = params;
        // 快照取物理世界实际值：避免四元数归一化误差导致静态体首帧回写触发多余同步。
        const BodyState3D initialState = m_World->GetState(body);
        binding.worldPosition = initialState.position;
        binding.worldRotation = NormalizeOrIdentity(initialState.rotation);
        m_Bindings.emplace(entityKey, binding);
        m_BodyToEntity[PackHandle(body)] = entityKey;

        GS_LOG_INFO("PhysicsSystem3D: 创建物理体 '{}'（type={}，shape={}，trigger={}）{}",
                    entity->name, BodyTypeName(params.type),
                    Collider3D::ShapeName(desc.type), desc.isTrigger,
                    ShapeBuildNote(desc.type));
    }
}

void PhysicsSystem3D::ReconcileBindings(Scene& scene) {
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

        const Rigidbody3D* rigidbody = entity->Get<Rigidbody3D>();
        const BodyParams currentParams = MakeParams(rigidbody);
        if (!SameParams(binding.params, currentParams)) {
            // 3D 接口尚未暴露运行期属性 setter：按当前位姿/速度重建物理体。
            const BodyState3D previousState = m_World->GetState(binding.body);
            const BodyHandle oldBody = binding.body;
            m_World->DestroyBody(oldBody);
            m_BodyToEntity.erase(PackHandle(oldBody));

            BodyDesc3D bodyDesc;
            bodyDesc.type = currentParams.type;
            bodyDesc.position = previousState.position;
            bodyDesc.rotation = NormalizeOrIdentity(previousState.rotation);
            bodyDesc.linearVelocity = previousState.linearVelocity;
            bodyDesc.angularVelocity = previousState.angularVelocity;
            bodyDesc.gravityScale = currentParams.gravityScale;
            bodyDesc.linearDamping = currentParams.linearDamping;
            bodyDesc.angularDamping = currentParams.angularDamping;
            bodyDesc.allowSleep = currentParams.allowSleep;
            const BodyHandle newBody = m_World->CreateBody(bodyDesc);
            if (newBody.IsNull()) {
                GS_LOG_WARN("PhysicsSystem3D: 实体 '{}' 刚体属性变更后重建物理体失败，移除绑定",
                            entity->name);
                it = m_Bindings.erase(it);
                continue;
            }
            binding.body = newBody;
            binding.shapes.clear(); // 旧形状句柄属于旧刚体；下面按 Collider3D 当前数据重建
            binding.params = currentParams;
            const BodyState3D newState = m_World->GetState(newBody);
            binding.worldPosition = newState.position;
            binding.worldRotation = NormalizeOrIdentity(newState.rotation);
            m_BodyToEntity[PackHandle(newBody)] = PackHandle(binding.entity);
            GS_LOG_INFO("PhysicsSystem3D: 重建实体 '{}' 物理体（type={}，gravityScale={}，"
                        "damping={}/{}，allowSleep={}）",
                        entity->name, BodyTypeName(currentParams.type),
                        currentParams.gravityScale, currentParams.linearDamping,
                        currentParams.angularDamping, currentParams.allowSleep);
        }

        Collider3D* collider = entity->Get<Collider3D>();
        if (collider == nullptr) {
            ++it;
            continue;
        }
        const ShapeDesc3D currentDesc = collider->ToShapeDesc3D();
        if (RejectShapeIfNeeded(*entity, currentDesc, currentParams.type, it->first)) {
            m_World->DestroyBody(binding.body);
            m_BodyToEntity.erase(PackHandle(binding.body));
            it = m_Bindings.erase(it);
            continue;
        }
        const bool shapesChanged =
            binding.shapes.size() != 1 || !SameShapeBinding(binding.shapes[0], currentDesc);
        if (!shapesChanged) {
            ++it;
            continue;
        }

        for (const ShapeBinding& shapeBinding : binding.shapes) {
            m_World->RemoveShape(binding.body, shapeBinding.shape);
        }
        binding.shapes.clear();
        const ShapeId newShape = m_World->AddShape(binding.body, currentDesc);
        if (newShape.IsNull()) {
            GS_LOG_WARN("PhysicsSystem3D: 实体 '{}' 运行期形状更新失败（形状 '{}' 被后端拒绝），"
                        "回收物理体并暂停重试直至形状或刚体类型变更",
                        entity->name, Collider3D::ShapeName(currentDesc.type));
            const u64 rejectSignature =
                RejectionSignature(currentParams.type, currentDesc.type) |
                (ValidateShapeDesc3D(currentDesc) ? 0ull : (1ull << 63));
            m_Rejected[it->first] = rejectSignature;
            m_World->DestroyBody(binding.body);
            m_BodyToEntity.erase(PackHandle(binding.body));
            it = m_Bindings.erase(it);
            continue;
        }
        binding.shapes.push_back(MakeShapeBinding(newShape, currentDesc));
        GS_LOG_INFO("PhysicsSystem3D: 重建实体 '{}' 碰撞形状（shape={}）{}", entity->name,
                    Collider3D::ShapeName(currentDesc.type),
                    ShapeBuildNote(currentDesc.type));
        ++it;
    }
}

void PhysicsSystem3D::SyncTransformsFromScene(Scene& scene) {
    for (auto& [key, binding] : m_Bindings) {
        (void)key;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            continue;
        }
        const glm::vec3 worldPosition = entity->transform.WorldPosition3D();
        const glm::quat worldRotation = ComputeWorldRotation(entity->transform);
        const bool moved = glm::length(worldPosition - binding.worldPosition) > kPositionSyncThreshold;
        const bool rotated = QuatDiffers(worldRotation, binding.worldRotation);
        if (!moved && !rotated) {
            continue;
        }
        const Rigidbody3D* rigidbody = entity->Get<Rigidbody3D>();
        const bool kinematic = rigidbody != nullptr &&
                               rigidbody->type == Rigidbody3D::Type::Kinematic;
        if (kinematic) {
            m_World->SetKinematicTarget(binding.body, worldPosition, worldRotation);
        } else {
            m_World->SetTransform(binding.body, worldPosition, worldRotation);
        }
        binding.worldPosition = worldPosition;
        binding.worldRotation = worldRotation;
    }
}

void PhysicsSystem3D::WriteBackTransforms(Scene& scene) {
    for (auto& [key, binding] : m_Bindings) {
        (void)key;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            continue;
        }
        const BodyState3D state = m_World->GetState(binding.body);
        const glm::quat stateRotation = NormalizeOrIdentity(state.rotation);
        const bool moved = glm::length(state.position - binding.worldPosition) > kPositionSyncThreshold;
        const bool rotated = QuatDiffers(stateRotation, binding.worldRotation);
        if (!moved && !rotated) {
            continue;
        }

        Transform& transform = entity->transform;
        if (transform.IsRoot()) {
            transform.SetLocalPosition(state.position);
            transform.SetLocalRotation(stateRotation);
        } else {
            Transform* parent = transform.GetParent();
            const glm::mat4 inverseParent = glm::inverse(parent->WorldMatrix());
            const glm::vec4 local = inverseParent * glm::vec4{state.position, 1.0f};
            transform.SetLocalPosition(glm::vec3{local.x, local.y, local.z});
            const glm::quat parentWorldRotation = ComputeWorldRotation(*parent);
            transform.SetLocalRotation(
                NormalizeOrIdentity(glm::conjugate(parentWorldRotation) * stateRotation));
        }
        binding.worldPosition = state.position;
        binding.worldRotation = stateRotation;
    }
}

void PhysicsSystem3D::ForwardEvents(Scene& scene) {
    GS_PROFILE_SCOPE("PHYS Events");
    std::vector<PhysicsEvent3D> events;
    m_World->DrainEvents(events);
    for (const PhysicsEvent3D& event : events) {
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
        const bool aCharacter = m_Characters.find(itA->second) != m_Characters.end();
        const bool bCharacter = m_Characters.find(itB->second) != m_Characters.end();
        // 角色默认不与 trigger 交互（§4.7）：查询跳过传感器，也不转发触发事件。
        if (event.isTrigger && (aCharacter || bCharacter)) {
            continue;
        }
        if (event.kind == PhysicsEvent3D::Kind::Begin) {
            scene.QueuePhysicsEvent(std::make_unique<CollisionEnter3DEvent>(
                entityA, entityB, event.point, event.normal, event.impulse, event.isTrigger));
        } else {
            scene.QueuePhysicsEvent(
                std::make_unique<CollisionExit3DEvent>(entityA, entityB, event.isTrigger));
        }
    }
}

// ---- CharacterController3D（M9.6）-------------------------------------------

CharacterHandle3D PhysicsSystem3D::CreateCharacter(const CharacterBinding& binding,
                                                   const glm::vec3& center,
                                                   const glm::quat& rotation,
                                                   const glm::vec3& velocity) const {
    if (m_CharacterBridge == nullptr) {
        return CharacterHandle3D{};
    }
    CharacterDesc3D desc;
    desc.position = center;
    desc.rotation = rotation;
    desc.linearVelocity = velocity;
    desc.radius = binding.radius;
    desc.height = binding.height;
    desc.slopeLimitDegrees = binding.slopeLimit;
    desc.mass = binding.mass;
    desc.friction = binding.friction;
    desc.enhancedSticking = binding.enhancedSticking;
    desc.layer = binding.layer;
    desc.mask = binding.mask;
    return m_CharacterBridge->CreateCharacter(desc);
}

void PhysicsSystem3D::DestroyCharacterBody(CharacterBinding& binding, bool resetControllerState) {
    if (m_CharacterBridge != nullptr && !binding.handle.IsNull()) {
        const BodyHandle eventBody = m_CharacterBridge->CharacterEventBody(binding.handle);
        m_CharacterBridge->DestroyCharacter(binding.handle);
        if (!eventBody.IsNull()) {
            m_BodyToEntity.erase(PackHandle(eventBody));
        }
    }
    binding.handle = CharacterHandle3D{};
    binding.trackValid = false;
    binding.trackBody = BodyHandle{};
    binding.jumpAscent = false;
    binding.hasSimulated = false;
    binding.lastGrounded = false;
    if (resetControllerState && binding.controller != nullptr) {
        CharacterController3D& controller = *binding.controller;
        controller.m_Grounded = false;
        controller.m_OnSteep = false;
        controller.m_Contact = false;
        controller.m_GroundState = CharacterGroundState3D::InAir;
        controller.m_GroundNormal = glm::vec3{0.0f, 1.0f, 0.0f};
        controller.m_GroundPosition = glm::vec3{0.0f, 0.0f, 0.0f};
        controller.m_Velocity = glm::vec3{0.0f, 0.0f, 0.0f};
        controller.m_GroundVelocity = glm::vec3{0.0f, 0.0f, 0.0f};
        controller.m_PlatformDelta = glm::vec3{0.0f, 0.0f, 0.0f};
        controller.m_GroundBody = BodyHandle{};
        controller.m_CoyoteTimer = 0.0f;
        controller.m_GroundProbe = CharacterController3D::ProbeDebug{};
        controller.m_StepProbe = CharacterController3D::ProbeDebug{};
    }
}

void PhysicsSystem3D::PruneCharacters(Scene& scene) {
    for (auto it = m_Characters.begin(); it != m_Characters.end();) {
        CharacterBinding& binding = it->second;
        Entity* entity = scene.Find(binding.entity);
        const CharacterController3D* controller =
            entity != nullptr ? entity->Get<CharacterController3D>() : nullptr;
        const bool conflict =
            entity != nullptr &&
            (entity->Get<Rigidbody3D>() != nullptr || entity->Get<Collider3D>() != nullptr);
        const bool stillValid = m_CharacterBridge != nullptr && entity != nullptr &&
                                entity->active && controller != nullptr && !conflict;
        if (stillValid) {
            ++it;
            continue;
        }
        DestroyCharacterBody(binding, controller != nullptr);
        it = m_Characters.erase(it);
    }
}

void PhysicsSystem3D::DiscoverCharacters(Scene& scene) {
    if (m_CharacterBridge == nullptr) {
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

    std::vector<Entity*> candidates;
    scene.ForEachEntity([&candidates](Entity& entity) {
        if (!entity.active || entity.id.IsNull()) {
            return;
        }
        if (entity.Get<CharacterController3D>() == nullptr) {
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
        CharacterController3D* controller = entity->Get<CharacterController3D>();
        if (entity->Get<Rigidbody3D>() != nullptr || entity->Get<Collider3D>() != nullptr) {
            if (warnOnce(entityKey, 0x01u)) {
                GS_LOG_WARN("CharacterController3D: 实体 '{}' 同时挂载了 Rigidbody3D/Collider3D"
                            "（与角色控制器互斥），已拒绝创建角色物理体",
                            entity->name);
            }
            continue;
        }
        if (!controller->ValidateParams()) {
            if (warnOnce(entityKey, 0x02u)) {
                GS_LOG_WARN("CharacterController3D: 实体 '{}' 参数非法，已拒绝创建角色物理体",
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
        binding.mass = controller->mass;
        binding.friction = controller->friction;
        binding.slopeLimit = controller->slopeLimit;
        binding.enhancedSticking = controller->enhancedSticking;
        binding.layer = controller->layer;
        binding.mask = controller->mask;

        const glm::vec3 position = entity->transform.WorldPosition3D();
        const glm::quat rotation = ComputeWorldRotation(entity->transform);
        const CharacterHandle3D handle =
            CreateCharacter(binding, position, rotation, glm::vec3{0.0f, 0.0f, 0.0f});
        if (handle.IsNull()) {
            if (warnOnce(entityKey, 0x04u)) {
                GS_LOG_WARN("CharacterController3D: 为实体 '{}' 创建角色物理体失败，已跳过",
                            entity->name);
            }
            continue;
        }
        binding.handle = handle;
        glm::vec3 initialCenter = position;
        glm::quat initialRotation = NormalizeOrIdentity(rotation);
        glm::vec3 initialVelocity{0.0f, 0.0f, 0.0f};
        if (m_CharacterBridge->GetCharacterState(handle, initialCenter, initialRotation,
                                                 initialVelocity)) {
            initialRotation = NormalizeOrIdentity(initialRotation);
        }
        binding.worldPosition = initialCenter;
        binding.worldRotation = initialRotation;
        binding.hasSimulated = false;
        binding.lastGrounded = false;
        const BodyHandle eventBody = m_CharacterBridge->CharacterEventBody(handle);
        m_BodyToEntity[PackHandle(eventBody)] = entityKey;
        m_Characters.emplace(entityKey, binding);
        m_CharacterWarnings.erase(entityKey);

        controller->m_Grounded = false;
        controller->m_OnSteep = false;
        controller->m_Contact = false;
        controller->m_GroundState = CharacterGroundState3D::InAir;
        controller->m_GroundNormal = glm::vec3{0.0f, 1.0f, 0.0f};
        controller->m_GroundPosition = glm::vec3{0.0f, 0.0f, 0.0f};
        controller->m_Velocity = glm::vec3{0.0f, 0.0f, 0.0f};
        controller->m_GroundVelocity = glm::vec3{0.0f, 0.0f, 0.0f};
        controller->m_PlatformDelta = glm::vec3{0.0f, 0.0f, 0.0f};
        controller->m_GroundBody = BodyHandle{};
        controller->m_CoyoteTimer = 0.0f;
        controller->m_GroundProbe = CharacterController3D::ProbeDebug{};
        controller->m_StepProbe = CharacterController3D::ProbeDebug{};

        GS_LOG_INFO("PhysicsSystem3D: 创建角色物理体 '{}'（shape=capsule，radius={:.2f}，"
                    "height={:.2f}，layer=0x{:08X}，mask=0x{:08X}）",
                    entity->name, binding.radius, binding.height, binding.layer, binding.mask);
    }
}

void PhysicsSystem3D::ReconcileCharacters(Scene& scene) {
    if (m_World == nullptr || m_CharacterBridge == nullptr) {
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
        CharacterController3D* controller = entity->Get<CharacterController3D>();
        if (controller == nullptr) {
            ++it;
            continue;
        }
        binding.controller = controller;
        binding.name = entity->name;
        if (!controller->ValidateParams()) {
            if (warnOnce(entityKey, 0x02u)) {
                GS_LOG_WARN("CharacterController3D: 实体 '{}' 运行期参数非法，已回收角色物理体",
                            entity->name);
            }
            DestroyCharacterBody(binding);
            it = m_Characters.erase(it);
            continue;
        }
        const bool buildParamsChanged =
            binding.radius != controller->radius || binding.height != controller->height ||
            binding.mass != controller->mass || binding.friction != controller->friction ||
            binding.slopeLimit != controller->slopeLimit ||
            binding.enhancedSticking != controller->enhancedSticking ||
            binding.layer != controller->layer || binding.mask != controller->mask;
        if (!buildParamsChanged) {
            ++it;
            continue;
        }
        glm::vec3 oldCenter = binding.worldPosition;
        glm::quat oldRotation = binding.worldRotation;
        glm::vec3 oldVelocity{0.0f, 0.0f, 0.0f};
        if (!m_CharacterBridge->GetCharacterState(binding.handle, oldCenter, oldRotation,
                                                  oldVelocity)) {
            oldCenter = binding.worldPosition;
            oldRotation = binding.worldRotation;
            oldVelocity = glm::vec3{0.0f, 0.0f, 0.0f};
        }
        oldRotation = NormalizeOrIdentity(oldRotation);
        DestroyCharacterBody(binding);
        binding.radius = controller->radius;
        binding.height = controller->height;
        binding.mass = controller->mass;
        binding.friction = controller->friction;
        binding.slopeLimit = controller->slopeLimit;
        binding.enhancedSticking = controller->enhancedSticking;
        binding.layer = controller->layer;
        binding.mask = controller->mask;
        const CharacterHandle3D handle =
            CreateCharacter(binding, oldCenter, oldRotation, oldVelocity);
        if (handle.IsNull()) {
            if (warnOnce(entityKey, 0x04u)) {
                GS_LOG_WARN("CharacterController3D: 实体 '{}' 重建角色物理体失败，已回收",
                            entity->name);
            }
            m_Characters.erase(it);
            continue;
        }
        binding.handle = handle;
        glm::vec3 newCenter = oldCenter;
        glm::quat newRotation = oldRotation;
        glm::vec3 newVelocity = oldVelocity;
        if (!m_CharacterBridge->GetCharacterState(handle, newCenter, newRotation, newVelocity)) {
            newCenter = oldCenter;
            newRotation = oldRotation;
            newVelocity = oldVelocity;
        }
        binding.worldPosition = newCenter;
        binding.worldRotation = NormalizeOrIdentity(newRotation);
        const BodyHandle eventBody = m_CharacterBridge->CharacterEventBody(handle);
        m_BodyToEntity[PackHandle(eventBody)] = entityKey;
        GS_LOG_INFO("CharacterController3D: 重建实体 '{}' 角色物理体（radius={:.2f}，height={:.2f}，"
                    "layer=0x{:08X}，mask=0x{:08X}）",
                    entity->name, binding.radius, binding.height, binding.layer, binding.mask);
        ++it;
    }
}

void PhysicsSystem3D::SyncCharacterTransformsFromScene(Scene& scene) {
    if (m_CharacterBridge == nullptr) {
        return;
    }
    for (auto& [key, binding] : m_Characters) {
        (void)key;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr || binding.handle.IsNull()) {
            continue;
        }
        const glm::vec3 worldPosition = entity->transform.WorldPosition3D();
        const glm::quat worldRotation = ComputeWorldRotation(entity->transform);
        const bool moved =
            glm::length(worldPosition - binding.worldPosition) > kPositionSyncThreshold;
        const bool rotated = QuatDiffers(worldRotation, binding.worldRotation);
        if (!moved && !rotated) {
            continue;
        }
        m_CharacterBridge->SetCharacterTransform(binding.handle, worldPosition, worldRotation);
        binding.worldPosition = worldPosition;
        binding.worldRotation = NormalizeOrIdentity(worldRotation);
        binding.trackValid = false;
        binding.trackBody = BodyHandle{};
        binding.jumpAscent = false;
        binding.lastGrounded = false;
        if (binding.controller != nullptr) {
            CharacterController3D& controller = *binding.controller;
            controller.m_Grounded = false;
            controller.m_OnSteep = false;
            controller.m_Contact = false;
            controller.m_GroundState = CharacterGroundState3D::InAir;
            controller.m_GroundNormal = glm::vec3{0.0f, 1.0f, 0.0f};
            controller.m_GroundPosition = glm::vec3{0.0f, 0.0f, 0.0f};
            controller.m_GroundVelocity = glm::vec3{0.0f, 0.0f, 0.0f};
            controller.m_PlatformDelta = glm::vec3{0.0f, 0.0f, 0.0f};
            controller.m_GroundBody = BodyHandle{};
            controller.m_CoyoteTimer = 0.0f;
            glm::vec3 center;
            glm::quat rotation;
            glm::vec3 velocity;
            if (m_CharacterBridge->GetCharacterState(binding.handle, center, rotation, velocity)) {
                controller.m_Velocity = velocity;
            }
        }
    }
}

bool PhysicsSystem3D::IsTrackedBodyValid(const CharacterBinding& binding) const {
    if (!binding.trackValid || binding.trackBody.IsNull()) {
        return false;
    }
    return m_BodyToEntity.find(PackHandle(binding.trackBody)) != m_BodyToEntity.end();
}

void PhysicsSystem3D::SimulateCharacters(float fixedDt) {
    for (auto& [key, binding] : m_Characters) {
        (void)key;
        if (binding.controller == nullptr) {
            continue;
        }
        SimulateCharacter(binding, *binding.controller, fixedDt);
    }
}

void PhysicsSystem3D::SimulateCharacter(CharacterBinding& binding,
                                        CharacterController3D& controller, float fixedDt) {
    if (m_CharacterBridge == nullptr || binding.handle.IsNull()) {
        return;
    }
    glm::vec3 pos{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 currentVelocity{0.0f, 0.0f, 0.0f};
    if (!m_CharacterBridge->GetCharacterState(binding.handle, pos, rotation, currentVelocity)) {
        return;
    }
    rotation = NormalizeOrIdentity(rotation);
    const float radius = controller.radius;
    const float halfSegment = std::max(controller.height * 0.5f - radius, 0.0f);
    const float halfHeight = halfSegment + radius;
    const float cosLimit = std::cos(controller.slopeLimit * kPi / 180.0f);
    const glm::vec3 up{0.0f, 1.0f, 0.0f};

    // 平台搬运：候选落点若撞到平台以外的实体则按轴退化，避免挤穿墙体/障碍。
    const auto blockedByOther = [&](const glm::vec3& candidate) {
        HitInfo3D hits[16];
        const usize count = m_CharacterBridge->OverlapCharacter(binding.handle, candidate,
                                                                  rotation, hits, 16);
        for (usize i = 0; i < count; ++i) {
            if (hits[i].body != binding.trackBody) {
                return true;
            }
        }
        return false;
    };
    const auto applyPlatformCarry = [&](const glm::vec3& delta) {
        if (!std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z) ||
            glm::length(delta) <= kProbeRangeEpsilon) {
            return;
        }
        glm::vec3 candidate = pos + delta;
        if (blockedByOther(candidate)) {
            candidate = pos;
            const glm::vec3 dx{delta.x, 0.0f, 0.0f};
            const glm::vec3 dy{0.0f, delta.y, 0.0f};
            const glm::vec3 dz{0.0f, 0.0f, delta.z};
            if (std::fabs(delta.x) > kProbeRangeEpsilon &&
                !blockedByOther(candidate + dx)) {
                candidate += dx;
            }
            if (std::fabs(delta.y) > kProbeRangeEpsilon &&
                !blockedByOther(candidate + dy)) {
                candidate += dy;
            }
            if (std::fabs(delta.z) > kProbeRangeEpsilon &&
                !blockedByOther(candidate + dz)) {
                candidate += dz;
            }
        }
        if (glm::length(candidate - pos) > kProbeRangeEpsilon) {
            pos = candidate;
            m_CharacterBridge->SetCharacterTransform(binding.handle, pos, rotation);
        }
    };

    // 动态/运动学平台搭载：kinematic 平台的目标位姿已由 PreStep 写入世界，
    // 这里按“当前位姿 → 目标位姿”的刚体变换把角色同步搬到目标位置；
    // 同一帧多个固定步时首个固定步后平台到位，后续步位移自然为 0。
    if (IsTrackedBodyValid(binding)) {
        const auto itEntity = m_BodyToEntity.find(PackHandle(binding.trackBody));
        const Binding* tracked = nullptr;
        if (itEntity != m_BodyToEntity.end()) {
            const auto itBinding = m_Bindings.find(itEntity->second);
            if (itBinding != m_Bindings.end()) {
                tracked = &itBinding->second;
            }
        }
        if (tracked == nullptr) {
            binding.trackValid = false;
        } else {
            const BodyState3D platformState = m_World->GetState(binding.trackBody);
            glm::vec3 delta{0.0f, 0.0f, 0.0f};
            if (tracked->params.type == BodyType::Kinematic) {
                const glm::vec3 oldPos = platformState.position;
                const glm::quat oldRot = NormalizeOrIdentity(platformState.rotation);
                const glm::vec3 newPos = tracked->worldPosition;
                const glm::quat newRot = NormalizeOrIdentity(tracked->worldRotation);
                if (glm::length(newPos - oldPos) > kProbeRangeEpsilon ||
                    QuatDiffers(newRot, oldRot)) {
                    const glm::quat deltaRotation = newRot * glm::conjugate(oldRot);
                    const glm::vec3 carried = newPos + deltaRotation * (pos - oldPos);
                    delta = carried - pos;
                }
            } else if (tracked->params.type == BodyType::Dynamic) {
                const glm::vec3 contactPoint =
                    controller.m_Contact ? controller.m_GroundPosition : pos;
                const glm::vec3 pointVelocity =
                    platformState.linearVelocity +
                    glm::cross(platformState.angularVelocity,
                               contactPoint - platformState.position);
                delta = pointVelocity * fixedDt;
            }
            applyPlatformCarry(delta);
        }
    }

    if (binding.jumpAscent && currentVelocity.y <= 0.0f) {
        binding.jumpAscent = false;
    }
    const bool prevGrounded = controller.m_Grounded;
    const bool prevSteep = controller.m_OnSteep;
    const bool contact = !binding.jumpAscent && controller.m_Contact;
    bool grounded = !binding.jumpAscent && controller.m_Grounded;
    bool onSteep = !binding.jumpAscent && controller.m_OnSteep;
    glm::vec3 groundNormal = contact ? controller.m_GroundNormal : glm::vec3{0.0f, 1.0f, 0.0f};

    controller.m_GroundProbe.active = true;
    controller.m_GroundProbe.from = pos;
    if (contact) {
        controller.m_GroundProbe.to = controller.m_GroundPosition;
        controller.m_GroundProbe.hit = true;
        controller.m_GroundProbe.point = controller.m_GroundPosition;
        controller.m_GroundProbe.normal = groundNormal;
    } else {
        controller.m_GroundProbe.to =
            pos - glm::vec3{0.0f, halfHeight + controller.skinWidth + kProbeRangeEpsilon, 0.0f};
        controller.m_GroundProbe.hit = false;
        controller.m_GroundProbe.point = glm::vec3{0.0f, 0.0f, 0.0f};
        controller.m_GroundProbe.normal = glm::vec3{0.0f, 0.0f, 0.0f};
    }

    if (contact) {
        controller.m_CoyoteTimer = controller.coyoteTime;
    } else {
        controller.m_CoyoteTimer = std::max(0.0f, controller.m_CoyoteTimer - fixedDt);
    }

    const glm::vec3 moveVelocity{binding.moveVelocity.x, 0.0f, binding.moveVelocity.z};
    const float moveSpeedValue = glm::length(moveVelocity);
    const bool hasInput = moveSpeedValue > kInputEpsilon;
    const glm::vec3 moveDir = hasInput ? (moveVelocity / moveSpeedValue) : glm::vec3{0.0f};

    const float gravityMagnitude = std::fabs(m_Settings.gravity.y);
    bool jumped = false;
    float jumpSpeed = 0.0f;
    if (controller.m_JumpRequested &&
        (grounded || onSteep || controller.m_CoyoteTimer > 0.0f)) {
        jumpSpeed = std::sqrt(2.0f * gravityMagnitude * controller.jumpHeight);
        jumped = true;
        binding.jumpAscent = true;
        binding.trackValid = false;
        binding.trackBody = BodyHandle{};
        controller.m_CoyoteTimer = 0.0f;
        grounded = false;
        onSteep = false;
        if (!binding.name.empty()) {
            GS_LOG_INFO("CharacterController3D '{}': 跳跃（vy={:.2f}，jumpHeight={:.2f}，"
                        "prevGrounded={}，prevSteep={}）",
                        binding.name, jumpSpeed, controller.jumpHeight,
                        prevGrounded ? "true" : "false", prevSteep ? "true" : "false");
        }
    }
    controller.m_JumpRequested = false;

    // 台阶前置探测（胶囊 sweep）：贴地横向发现非可行走障碍（近竖直竖板/棱边）→
    // 抬升净空/高位前扫 → 向下 sweep 取台阶顶面 → 台面内侧上方垂直间隙检查无重叠后落位。
    // onSteep 也允许探测：胶囊压在台阶竖板/棱边时 PostSimulation 可能报 OnSteepGround
    // 而非 grounded，若不处理会卡在台阶前。
    controller.m_StepProbe = CharacterController3D::ProbeDebug{};
    if (!jumped && (grounded || onSteep) && controller.stepHeight > 0.0f && hasInput) {
        const float reach = controller.skinWidth;
        const glm::vec3 lowStart = pos + up * (controller.skinWidth + kProbeRangeEpsilon);
        HitInfo3D lowHit;
        const bool lowHitAny = m_CharacterBridge->SweepCharacter(
            binding.handle, lowStart, rotation, moveDir * reach, lowHit);
        controller.m_StepProbe.active = true;
        controller.m_StepProbe.from = lowStart;
        controller.m_StepProbe.to = lowStart + moveDir * reach;
        controller.m_StepProbe.hit = lowHitAny;
        controller.m_StepProbe.point =
            lowHitAny ? lowHit.point : glm::vec3{0.0f, 0.0f, 0.0f};
        controller.m_StepProbe.normal =
            lowHitAny ? lowHit.normal : glm::vec3{0.0f, 0.0f, 0.0f};

        bool obstacle = false;
        glm::vec3 lowNormal{0.0f, 1.0f, 0.0f};
        if (lowHitAny && NormalizeSafe3D(lowHit.normal, lowNormal)) {
            obstacle = !IsWalkableNormal3D(lowNormal, cosLimit) &&
                       lowNormal.y <= kStepObstacleMaxUpNormal;
        }
        if (obstacle) {
            // Jolt Character 静置时脚底允许少量嵌入地面/竖板（接触 slop）：若从当前位置
            // 原点上扫，CastShape 会因初始重叠直接判 blocked。改为先把胶囊抬到高位的
            // 目标点，用 Overlap 检查抬升后净空（顶棚/悬挑），再高位前扫确认无高墙。
            const float lift = controller.stepHeight + 2.0f * controller.skinWidth;
            const glm::vec3 highStart = pos + up * lift;
            HitInfo3D overheadHits[16];
            const usize overheadCount = m_CharacterBridge->OverlapCharacter(
                binding.handle, highStart, rotation, overheadHits, 16);
            if (overheadCount == 0) {
                // 抬到 lift 高度后前进到竖板外侧 skinWidth 处（胶囊刚好落上台阶沿），
                // 再向下扫掠取台阶顶面；落位前检查上方无重叠，避免卡墙。
                const float riserAlong = std::max(glm::dot(lowHit.point - pos, moveDir), 0.0f);
                const float advance = riserAlong + controller.skinWidth;
                HitInfo3D highHit;
                const bool highBlocked = m_CharacterBridge->SweepCharacter(
                    binding.handle, highStart, rotation, moveDir * advance, highHit);
                if (!highBlocked) {
                    const glm::vec3 downStart = highStart + moveDir * advance;
                    const float downRange =
                        lift + controller.skinWidth + kProbeRangeEpsilon;
                    HitInfo3D downHit;
                    glm::vec3 topNormal{0.0f, 1.0f, 0.0f};
                    if (m_CharacterBridge->SweepCharacter(binding.handle, downStart, rotation,
                                                           -up * downRange, downHit) &&
                        NormalizeSafe3D(downHit.normal, topNormal) &&
                        IsWalkableNormal3D(topNormal, cosLimit)) {
                        const float bottomY = pos.y - halfHeight;
                        const float raise = downHit.point.y - bottomY;
                        if (raise > controller.skinWidth &&
                            raise <= controller.stepHeight + 2.0f * controller.skinWidth) {
                            const glm::vec3 candidate{
                                downStart.x, downHit.point.y + halfHeight, downStart.z};
                            const glm::vec3 testCenter = candidate + up * controller.skinWidth;
                            HitInfo3D overlaps[16];
                            const usize overlapCount = m_CharacterBridge->OverlapCharacter(
                                binding.handle, testCenter, rotation, overlaps, 16);
                            if (overlapCount == 0) {
                                pos = candidate;
                                groundNormal = topNormal;
                                m_CharacterBridge->SetCharacterTransform(binding.handle, pos,
                                                                         rotation);
                                if (!binding.name.empty()) {
                                    GS_LOG_INFO("CharacterController3D '{}': 台阶抬升"
                                                "（raise={:.2f}m，pos=({:.2f}, {:.2f}, {:.2f})）",
                                                binding.name, raise, pos.x, pos.y, pos.z);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    glm::vec3 appliedVelocity{0.0f, 0.0f, 0.0f};
    const glm::vec3 gravity = m_Settings.gravity;
    if (jumped) {
        glm::vec3 velocity = currentVelocity;
        if (hasInput) {
            const float airScale = std::clamp(controller.airControl, 0.0f, 1.0f);
            velocity.x = moveVelocity.x * airScale;
            velocity.z = moveVelocity.z * airScale;
        }
        velocity.y = jumpSpeed;
        m_CharacterBridge->SetCharacterVelocity(binding.handle, velocity);
        appliedVelocity = velocity;
    } else if (grounded) {
        // 目标速度沿坡面切向，且水平分量恒为期望水平速度（坡面移动不减速）；
        // 重力不交给后端积分，静止在坡上时切向速度精确为 0。
        glm::vec3 desired{0.0f, 0.0f, 0.0f};
        if (hasInput) {
            desired.x = moveVelocity.x;
            desired.z = moveVelocity.z;
            if (groundNormal.y > 1.0e-4f) {
                desired.y = -(desired.x * groundNormal.x + desired.z * groundNormal.z) /
                            groundNormal.y;
            }
        }
        m_CharacterBridge->SetCharacterVelocity(binding.handle, desired);
        appliedVelocity = desired;
    } else {
        glm::vec3 velocity = currentVelocity + gravity * fixedDt;
        if (hasInput) {
            const float airScale = std::clamp(controller.airControl, 0.0f, 1.0f);
            velocity.x = moveVelocity.x * airScale;
            velocity.z = moveVelocity.z * airScale;
        }
        m_CharacterBridge->SetCharacterVelocity(binding.handle, velocity);
        appliedVelocity = velocity;
    }

    controller.m_Velocity = appliedVelocity;
    // 脚下接触状态由 PostSimulateCharacters 按 PostSimulation 结果刷新；
    // 这里同步本次跳跃后的即时地面语义（对齐 2D 在 Simulate 内的状态更新）。
    controller.m_Grounded = grounded && !jumped;
    controller.m_OnSteep = onSteep;
    controller.m_Contact = contact && !jumped;
    if (jumped) {
        controller.m_GroundState = CharacterGroundState3D::InAir;
    }
    controller.m_GroundNormal = groundNormal;
}

void PhysicsSystem3D::PostSimulateCharacters(float fixedDt) {
    if (m_CharacterBridge == nullptr) {
        return;
    }
    usize processed = 0;
    for (auto& [key, binding] : m_Characters) {
        (void)key;
        if (binding.controller == nullptr) {
            continue;
        }
        CharacterController3D& controller = *binding.controller;
        // §4.7 时序契约：PostSimulation 全工程仅此一处调用，紧随世界 Update 之后。
        MoveResult3D result =
            m_CharacterBridge->PostSimulation(binding.handle, fixedDt, controller.skinWidth);
        ++processed;

        if (binding.jumpAscent && result.linearVelocity.y <= 0.0f) {
            binding.jumpAscent = false;
        }
        const bool ascending = binding.jumpAscent && result.linearVelocity.y > 0.0f;
        bool effGrounded = result.grounded;
        bool effSteep = result.groundState == CharacterGroundState3D::OnSteepGround;
        bool effContact = result.supported || result.contact;
        CharacterGroundState3D effState = result.groundState;
        glm::vec3 effNormal = result.groundNormal;
        glm::vec3 effGroundVelocity = result.groundVelocity;
        glm::vec3 effPlatformDelta = result.platformDelta;
        glm::vec3 effGroundPosition = result.groundPosition;
        BodyHandle effGroundBody = result.groundBody;
        if (ascending) {
            effGrounded = false;
            effSteep = false;
            effContact = false;
            effState = CharacterGroundState3D::InAir;
            effNormal = glm::vec3{0.0f, 1.0f, 0.0f};
            effGroundVelocity = glm::vec3{0.0f, 0.0f, 0.0f};
            effPlatformDelta = glm::vec3{0.0f, 0.0f, 0.0f};
            effGroundPosition = glm::vec3{0.0f, 0.0f, 0.0f};
            effGroundBody = BodyHandle{};
        }
        if (effContact && !effGroundBody.IsNull() &&
            effGroundBody == m_CharacterBridge->CharacterEventBody(binding.handle)) {
            effGrounded = false;
            effSteep = false;
            effContact = false;
            effState = CharacterGroundState3D::InAir;
            effGroundBody = BodyHandle{};
        }
        if (effGrounded && !binding.lastGrounded && binding.hasSimulated &&
            !binding.jumpAscent && !binding.name.empty()) {
            GS_LOG_INFO("CharacterController3D '{}': 落地（vy={:.2f}，pos=({:.2f}, {:.2f}, {:.2f})）",
                        binding.name, result.linearVelocity.y, result.position.x,
                        result.position.y, result.position.z);
        }
        binding.lastGrounded = effGrounded;
        binding.hasSimulated = true;

        const bool trackable =
            effContact && !binding.jumpAscent && !effGroundBody.IsNull() &&
            m_BodyToEntity.find(PackHandle(effGroundBody)) != m_BodyToEntity.end();
        if (trackable) {
            binding.trackValid = true;
            binding.trackBody = effGroundBody;
        } else {
            binding.trackValid = false;
            binding.trackBody = BodyHandle{};
        }

        controller.m_Grounded = effGrounded;
        controller.m_OnSteep = effSteep;
        controller.m_Contact = effContact;
        controller.m_GroundState = effState;
        controller.m_GroundNormal = effNormal;
        controller.m_GroundPosition = effGroundPosition;
        controller.m_Velocity = result.linearVelocity;
        controller.m_GroundVelocity = effGroundVelocity;
        controller.m_PlatformDelta = effPlatformDelta;
        controller.m_GroundBody = effGroundBody;
        if (effContact) {
            controller.m_CoyoteTimer = controller.coyoteTime;
        }
    }
    GS_ASSERT(processed == m_Characters.size(),
              "PhysicsSystem3D: PostSimulation 调用数与角色绑定数不一致");
}

void PhysicsSystem3D::WriteBackCharacterTransforms(Scene& scene) {
    if (m_CharacterBridge == nullptr || m_World == nullptr) {
        return;
    }
    for (auto& [key, binding] : m_Characters) {
        (void)key;
        Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr || binding.handle.IsNull()) {
            continue;
        }
        glm::vec3 center{0.0f, 0.0f, 0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 velocity{0.0f, 0.0f, 0.0f};
        if (!m_CharacterBridge->GetCharacterState(binding.handle, center, rotation, velocity)) {
            continue;
        }
        rotation = NormalizeOrIdentity(rotation);
        if (binding.controller != nullptr) {
            binding.controller->m_Velocity = velocity;
        }
        const bool moved =
            glm::length(center - binding.worldPosition) > kPositionSyncThreshold;
        const bool rotated = QuatDiffers(rotation, binding.worldRotation);
        if (!moved && !rotated) {
            continue;
        }
        Transform& transform = entity->transform;
        if (transform.IsRoot()) {
            transform.SetLocalPosition(center);
            transform.SetLocalRotation(rotation);
        } else {
            Transform* parent = transform.GetParent();
            const glm::mat4 inverseParent = glm::inverse(parent->WorldMatrix());
            const glm::vec4 local = inverseParent * glm::vec4{center, 1.0f};
            transform.SetLocalPosition(glm::vec3{local.x, local.y, local.z});
            const glm::quat parentWorldRotation = ComputeWorldRotation(*parent);
            transform.SetLocalRotation(
                NormalizeOrIdentity(glm::conjugate(parentWorldRotation) * rotation));
        }
        binding.worldPosition = center;
        binding.worldRotation = rotation;
    }
}

bool PhysicsSystem3D::TryGetBodyPose(Handle entity, glm::vec3& outPosition,
                                    glm::quat& outRotation) const {
    if (m_World == nullptr) {
        return false;
    }
    const auto it = m_Bindings.find(PackHandle(entity));
    if (it == m_Bindings.end()) {
        return false;
    }
    const BodyState3D state = m_World->GetState(it->second.body);
    outPosition = state.position;
    outRotation = NormalizeOrIdentity(state.rotation);
    return true;
}

bool PhysicsSystem3D::TryGetCharacterPose(Handle entity, glm::vec3& outCenter,
                                          glm::quat& outRotation) const {
    if (m_CharacterBridge == nullptr) {
        return false;
    }
    const auto it = m_Characters.find(PackHandle(entity));
    if (it == m_Characters.end() || it->second.handle.IsNull()) {
        return false;
    }
    glm::vec3 velocity{0.0f, 0.0f, 0.0f};
    if (!m_CharacterBridge->GetCharacterState(it->second.handle, outCenter, outRotation,
                                               velocity)) {
        return false;
    }
    outRotation = NormalizeOrIdentity(outRotation);
    return true;
}

bool PhysicsSystem3D::SetGravity(const glm::vec3& gravity) {
    if (!std::isfinite(gravity.x) || !std::isfinite(gravity.y) ||
        !std::isfinite(gravity.z)) {
        GS_LOG_WARN("PhysicsSystem3D: SetGravity 含非有限值，已忽略");
        return false;
    }
    m_Settings.gravity = gravity;
    if (m_World != nullptr) {
        m_World->SetGravity(gravity);
    }
    return true;
}

std::string PhysicsSystem3D::DumpBindings(const Scene& scene) const {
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
                            std::format("[3D] #{} '?' body=#{} shapes={} STALE",
                                        binding.entity.index, binding.body.index,
                                        binding.shapes.size())});
            continue;
        }
        const Collider3D* collider = entity->Get<Collider3D>();
        const usize expected = collider != nullptr ? 1 : 0;
        const char* shapeName =
            collider != nullptr ? Collider3D::ShapeName(collider->shape) : "none";
        rows.push_back(
            {entity->id.index, entity->id.generation,
             std::format("[3D] #{} '{}' active={} collider={} body=#{} shapes={}/{} {}",
                         entity->id.index, entity->name, entity->active ? 1 : 0, shapeName,
                         binding.body.index, binding.shapes.size(), expected,
                         binding.shapes.size() == expected ? "OK" : "MISMATCH")});
    }
    for (const auto& [key, binding] : m_Characters) {
        (void)key;
        const Entity* entity = scene.Find(binding.entity);
        if (entity == nullptr) {
            rows.push_back({binding.entity.index, binding.entity.generation,
                            std::format("[3D-CHAR] #{} '?' handle={} STALE",
                                        binding.entity.index, binding.handle.index)});
            continue;
        }
        rows.push_back(
            {entity->id.index, entity->id.generation,
             std::format("[3D-CHAR] #{} '{}' active={} handle={} r={:.2f} h={:.2f} OK",
                         entity->id.index, entity->name, entity->active ? 1 : 0,
                         binding.handle.index, binding.radius, binding.height)});
    }
    scene.ForEachEntity([&](const Entity& entity) {
        if (!entity.active || entity.id.IsNull() || entity.Get<Collider3D>() == nullptr ||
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
             std::format("[3D-UNBOUND] #{} '{}' active=1 (尚无物理体)",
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
        "PhysicsSystem3D: 绑定={} 角色={} 未绑定={} gravity=({:.2f}, {:.2f}, {:.2f})\n",
        m_Bindings.size(), m_Characters.size(), unbound, m_Settings.gravity.x,
        m_Settings.gravity.y, m_Settings.gravity.z);
    for (const Row& row : rows) {
        out += row.line;
        out.push_back('\n');
    }
    return out;
}

} // namespace gs
