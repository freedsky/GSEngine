#include "physics/backend/box2d/Box2DWorld2D.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <malloc.h>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <box2d/box2d.h>

#include "core/Log.h"
#include "core/SlotMap.h"
#include "physics/backend/box2d/Box2DConv.h"

namespace gs {
namespace {

constexpr float kGeometryEpsilon = 1.0e-6f;

u64 PackHandle(Handle handle) noexcept {
    return (static_cast<u64>(handle.generation) << 32) | static_cast<u64>(handle.index);
}

Handle UnpackHandle(u64 packed) noexcept {
    return Handle{static_cast<u32>(packed & 0xFFFFFFFFull),
                  static_cast<u32>(packed >> 32)};
}

void* HandleToUserData(Handle handle) noexcept {
    return reinterpret_cast<void*>(static_cast<uintptr_t>(PackHandle(handle)));
}

Handle UserDataToHandle(void* userData) noexcept {
    return UnpackHandle(static_cast<u64>(reinterpret_cast<uintptr_t>(userData)));
}

void WakeIfDynamic(b2BodyId bodyId) {
    if (b2Body_GetType(bodyId) == b2_dynamicBody) {
        b2Body_SetAwake(bodyId, true);
    }
}

glm::vec2 Rotate2D(const glm::vec2& value, float radians) noexcept {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return glm::vec2{value.x * c - value.y * s, value.x * s + value.y * c};
}

const char* ShapeTypeName(ShapeType2D type) noexcept {
    switch (type) {
        case ShapeType2D::Box:
            return "box";
        case ShapeType2D::Circle:
            return "circle";
        case ShapeType2D::Capsule:
            return "capsule";
        case ShapeType2D::Polygon:
            return "polygon";
    }
    return "box";
}

bool FiniteVec2(const glm::vec2& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y);
}

float Cross2D(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c) noexcept {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool IsConvexPolygon(const glm::vec2* points, u8 count) noexcept {
    if (points == nullptr || count < 3 || count > ShapeDesc2D::kMaxPolygonVertices) {
        return false;
    }
    for (u8 i = 0; i < count; ++i) {
        if (!FiniteVec2(points[i])) {
            return false;
        }
    }
    for (u8 i = 0; i < count; ++i) {
        for (u8 j = static_cast<u8>(i + 1); j < count; ++j) {
            const glm::vec2 delta = points[i] - points[j];
            if (delta.x * delta.x + delta.y * delta.y <= 1.0e-10f) {
                return false;
            }
        }
    }
    bool allPositive = true;
    bool allNegative = true;
    for (u8 i = 0; i < count; ++i) {
        const float cross = Cross2D(points[i], points[(i + 1) % count],
                                    points[(i + 2) % count]);
        if (std::fabs(cross) <= kGeometryEpsilon) {
            return false;
        }
        if (cross > 0.0f) {
            allNegative = false;
        } else {
            allPositive = false;
        }
    }
    if (!allPositive && !allNegative) {
        return false;
    }
    for (u8 i = 0; i < count; ++i) {
        const glm::vec2& a = points[i];
        const glm::vec2& b = points[(i + 1) % count];
        for (u8 j = static_cast<u8>(i + 1); j < count; ++j) {
            if (j == i || j == (i + 1) % count || (j + 1) % count == i) {
                continue;
            }
            const glm::vec2& c = points[j];
            const glm::vec2& d = points[(j + 1) % count];
            const float c1 = Cross2D(a, b, c);
            const float c2 = Cross2D(a, b, d);
            const float c3 = Cross2D(c, d, a);
            const float c4 = Cross2D(c, d, b);
            if (((c1 > kGeometryEpsilon && c2 < -kGeometryEpsilon) ||
                 (c1 < -kGeometryEpsilon && c2 > kGeometryEpsilon)) &&
                ((c3 > kGeometryEpsilon && c4 < -kGeometryEpsilon) ||
                 (c3 < -kGeometryEpsilon && c4 > kGeometryEpsilon))) {
                return false;
            }
        }
    }
    double twiceArea = 0.0;
    for (u8 i = 0; i < count; ++i) {
        const glm::vec2& p = points[i];
        const glm::vec2& q = points[(i + 1) % count];
        twiceArea += static_cast<double>(p.x) * q.y - static_cast<double>(p.y) * q.x;
    }
    return std::fabs(twiceArea) > 1.0e-4;
}

bool ValidateShapeDesc(const ShapeDesc2D& shape) noexcept {
    if (!FiniteVec2(shape.offset) || !std::isfinite(shape.radians) ||
        !std::isfinite(shape.density) || !std::isfinite(shape.friction) ||
        !std::isfinite(shape.restitution) || shape.density < 0.0f || shape.friction < 0.0f ||
        shape.restitution < 0.0f) {
        return false;
    }
    switch (shape.type) {
        case ShapeType2D::Box:
            return FiniteVec2(shape.halfExtents) && shape.halfExtents.x > 0.0f &&
                   shape.halfExtents.y > 0.0f;
        case ShapeType2D::Circle:
            return std::isfinite(shape.radius) && shape.radius > 0.0f;
        case ShapeType2D::Capsule:
            return std::isfinite(shape.radius) && shape.radius > 0.0f &&
                   std::isfinite(shape.height) && shape.height > 0.0f;
        case ShapeType2D::Polygon:
            return IsConvexPolygon(shape.vertices, shape.vertexCount);
    }
    return false;
}

bool BuildQueryProxy(const ShapeDesc2D& shape, float radians, b2ShapeProxy& out) noexcept {
    if (!ValidateShapeDesc(shape)) {
        return false;
    }
    out = b2ShapeProxy{};
    const float shapeRot = radians + shape.radians;
    const glm::vec2 rotatedOffset = Rotate2D(shape.offset, radians);
    const auto toQuery = [&](const glm::vec2& local) {
        return ToB2Linear(Rotate2D(local, shapeRot) + rotatedOffset);
    };
    switch (shape.type) {
        case ShapeType2D::Box: {
            const glm::vec2 half = shape.halfExtents;
            out.points[0] = toQuery(glm::vec2{-half.x, -half.y});
            out.points[1] = toQuery(glm::vec2{half.x, -half.y});
            out.points[2] = toQuery(glm::vec2{half.x, half.y});
            out.points[3] = toQuery(glm::vec2{-half.x, half.y});
            out.count = 4;
            out.radius = 0.0f;
            break;
        }
        case ShapeType2D::Circle: {
            out.points[0] = ToB2Linear(rotatedOffset);
            out.count = 1;
            out.radius = ToB2Length(shape.radius);
            break;
        }
        case ShapeType2D::Capsule: {
            const float halfSegment =
                std::max(shape.height - 2.0f * shape.radius, 0.0f) * 0.5f;
            out.points[0] = toQuery(glm::vec2{0.0f, -halfSegment});
            out.points[1] = toQuery(glm::vec2{0.0f, halfSegment});
            out.count = 2;
            out.radius = ToB2Length(shape.radius);
            break;
        }
        case ShapeType2D::Polygon: {
            for (u8 i = 0; i < shape.vertexCount; ++i) {
                out.points[i] = toQuery(shape.vertices[i]);
            }
            out.count = static_cast<int>(shape.vertexCount);
            out.radius = 0.0f;
            break;
        }
    }
    return out.count > 0;
}

struct ContactKey {
    u64 shapeA = 0;
    u64 shapeB = 0;
    bool sensor = false;

    bool operator==(const ContactKey& other) const noexcept {
        return shapeA == other.shapeA && shapeB == other.shapeB && sensor == other.sensor;
    }
};

struct ContactKeyHash {
    std::size_t operator()(const ContactKey& key) const noexcept {
        std::size_t h = std::hash<u64>{}(key.shapeA);
        h ^= std::hash<u64>{}(key.shapeB) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= std::hash<bool>{}(key.sensor) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        return h;
    }
};

ContactKey MakeContactKey(ShapeId a, ShapeId b, bool sensor) noexcept {
    const u64 pa = PackHandle(a);
    const u64 pb = PackHandle(b);
    ContactKey key;
    key.shapeA = std::min(pa, pb);
    key.shapeB = std::max(pa, pb);
    key.sensor = sensor;
    return key;
}

// ---- M9.7 分配桥：Box2D b2Alloc/b2Free → gs 计数与内存释放检查 ----------------
// 分配桥必须早于任何 b2World 创建安装；b2GetByteCount 与自记 live 字节双计数，
// 最后一个世界销毁后两者都应回到 0（计数不匹配或残留字节打 WARN 供验收断言）。
std::once_flag g_Box2DAllocatorOnce;
std::atomic<long long> g_Box2DLiveBytes{0};
std::atomic<unsigned long long> g_Box2DAllocCount{0};
std::atomic<unsigned long long> g_Box2DFreeCount{0};
std::atomic<int> g_Box2DWorldCount{0};

void* Box2DTrackedAlloc(size_t size, int alignment) {
    const size_t align = alignment > 0 ? static_cast<size_t>(alignment) : 16u;
    void* ptr = _aligned_malloc(size, align);
    if (ptr != nullptr) {
        g_Box2DLiveBytes.fetch_add(static_cast<long long>(size), std::memory_order_relaxed);
        g_Box2DAllocCount.fetch_add(1, std::memory_order_relaxed);
    }
    return ptr;
}

void Box2DTrackedFree(void* mem, size_t size) {
    if (mem == nullptr) {
        return;
    }
    g_Box2DLiveBytes.fetch_sub(static_cast<long long>(size), std::memory_order_relaxed);
    g_Box2DFreeCount.fetch_add(1, std::memory_order_relaxed);
    _aligned_free(mem);
}

void EnsureBox2DAllocator() {
    std::call_once(g_Box2DAllocatorOnce, []() {
        b2SetAllocator(&Box2DTrackedAlloc, &Box2DTrackedFree);
        GS_LOG_INFO("Box2D: 分配桥已接入 gs 计数（b2SetAllocator + b2GetByteCount）");
    });
}

} // namespace

struct Box2DWorld2D::Impl {
    struct BodyRecord {
        b2BodyId bodyId{};
        std::vector<ShapeId> shapes;
        std::vector<JointHandle> joints;
        float explicitMass = 0.0f;
    };

    struct ShapeRecord {
        b2ShapeId shapeId{};
        ShapeId handle{};
        BodyHandle body;
        b2BodyId bodyId{};
    };

    struct JointRecord {
        b2JointId jointId{};
        BodyHandle bodyA;
        BodyHandle bodyB;
    };

    b2WorldId worldId{};
    PhysicsSettings2D settings;
    SlotMap<BodyRecord> bodies;
    SlotMap<ShapeRecord> shapes;
    SlotMap<JointRecord> joints;
    std::vector<PhysicsEvent2D> pendingEvents;
    // key = 成对形状；value = 首次 Begin 时的 (bodyA, bodyB) 顺序，供合成 End 保持对称。
    using ContactBodies = std::pair<BodyHandle, BodyHandle>;
    std::unordered_map<ContactKey, ContactBodies, ContactKeyHash> activeContacts;

    explicit Impl(const PhysicsSettings2D& inSettings) : settings(inSettings) {
        b2WorldDef def = b2DefaultWorldDef();
        def.gravity = ToB2Position(settings.gravity);
        // M9.2 预留任务系统注入点：提供回调时走宿主任务系统，
        // 未提供时 workerCount=1 保持 Box2D 单线程默认路径（>1 走 Box2D 内置调度）。
        def.workerCount = std::max(settings.taskSystem.workerCount, 1);
        if (settings.taskSystem.enqueueTask != nullptr &&
            settings.taskSystem.finishTask != nullptr) {
            def.enqueueTask = reinterpret_cast<b2EnqueueTaskCallbackFcn*>(
                settings.taskSystem.enqueueTask);
            def.finishTask = reinterpret_cast<b2FinishTaskCallbackFcn*>(
                settings.taskSystem.finishTask);
            def.userTaskContext = settings.taskSystem.userContext;
        }
        worldId = b2CreateWorld(&def);
        if (!b2World_IsValid(worldId)) {
            GS_LOG_ERROR("Box2DWorld2D: b2CreateWorld 失败");
        }
    }

    ~Impl() {
        if (b2World_IsValid(worldId)) {
            b2DestroyWorld(worldId);
        }
    }

    [[nodiscard]] const ShapeRecord* ResolveShape(b2ShapeId shapeId) const {
        if (!b2Shape_IsValid(shapeId)) {
            return nullptr;
        }
        const Handle handle = UserDataToHandle(b2Shape_GetUserData(shapeId));
        return shapes.Get(handle);
    }

    void RemoveShapeContacts(ShapeId shape) {
        const u64 packed = PackHandle(shape);
        for (auto it = activeContacts.begin(); it != activeContacts.end();) {
            if (it->first.shapeA != packed && it->first.shapeB != packed) {
                ++it;
                continue;
            }
            // 形状销毁会让 Box2D 静默丢弃接触：在记录失效前补发 End 边沿，
            // 与 Jolt 的 DestroyBody/桥接销毁行为一致。
            PhysicsEvent2D event;
            event.kind = PhysicsEvent2D::Kind::End;
            event.bodyA = it->second.first;
            event.bodyB = it->second.second;
            event.isTrigger = it->first.sensor;
            pendingEvents.push_back(event);
            it = activeContacts.erase(it);
        }
    }

    void ApplyMassOverride(BodyRecord& record) {
        const b2BodyId bodyId = record.bodyId;
        if (record.explicitMass <= 0.0f || !b2Body_IsValid(bodyId) ||
            b2Body_GetType(bodyId) != b2_dynamicBody) {
            return;
        }
        b2MassData massData = b2Body_GetMassData(bodyId);
        if (massData.mass > 1.0e-8f) {
            massData.rotationalInertia *= record.explicitMass / massData.mass;
        } else {
            massData.rotationalInertia = 0.0f;
        }
        massData.mass = record.explicitMass;
        const b2MotionLocks locks = b2Body_GetMotionLocks(bodyId);
        if (locks.angularZ) {
            massData.rotationalInertia = 0.0f;
        }
        b2Body_SetMassData(bodyId, massData);
    }

    void DestroyJointInternal(JointHandle joint) {
        const JointRecord* record = joints.Get(joint);
        if (record == nullptr) {
            return;
        }
        const b2JointId jointId = record->jointId;
        const BodyHandle bodyA = record->bodyA;
        const BodyHandle bodyB = record->bodyB;
        if (b2Joint_IsValid(jointId)) {
            b2DestroyJoint(jointId);
        }
        if (BodyRecord* bodyRecord = bodies.Get(bodyA); bodyRecord != nullptr) {
            auto& owned = bodyRecord->joints;
            owned.erase(std::remove(owned.begin(), owned.end(), joint), owned.end());
        }
        if (BodyRecord* bodyRecord = bodies.Get(bodyB); bodyRecord != nullptr) {
            auto& owned = bodyRecord->joints;
            owned.erase(std::remove(owned.begin(), owned.end(), joint), owned.end());
        }
        joints.Destroy(joint);
    }

    void CollectEvents() {
        b2ContactEvents contactEvents = b2World_GetContactEvents(worldId);

        // 先处理 end 再处理 begin：同一对形状在同一步内结束又重触时边沿顺序正确。
        for (int i = 0; i < contactEvents.endCount; ++i) {
            const b2ContactEndTouchEvent& native = contactEvents.endEvents[i];
            const ShapeRecord* shapeA = ResolveShape(native.shapeIdA);
            const ShapeRecord* shapeB = ResolveShape(native.shapeIdB);
            if (shapeA == nullptr || shapeB == nullptr) {
                continue;
            }
            if (activeContacts.erase(MakeContactKey(shapeA->handle, shapeB->handle, false)) == 0) {
                continue; // 状态表里没有的接触对不重复派发 exit
            }
            PhysicsEvent2D event;
            event.kind = PhysicsEvent2D::Kind::End;
            event.bodyA = shapeA->body;
            event.bodyB = shapeB->body;
            event.isTrigger = false;
            pendingEvents.push_back(event);
        }
        for (int i = 0; i < contactEvents.beginCount; ++i) {
            const b2ContactBeginTouchEvent& native = contactEvents.beginEvents[i];
            const ShapeRecord* shapeA = ResolveShape(native.shapeIdA);
            const ShapeRecord* shapeB = ResolveShape(native.shapeIdB);
            if (shapeA == nullptr || shapeB == nullptr) {
                continue;
            }
            if (!activeContacts
                     .emplace(MakeContactKey(shapeA->handle, shapeB->handle, false),
                              ContactBodies{shapeA->body, shapeB->body})
                     .second) {
                continue; // 已在接触状态表中：避免每帧重复派发 enter
            }
            PhysicsEvent2D event;
            event.kind = PhysicsEvent2D::Kind::Begin;
            event.bodyA = shapeA->body;
            event.bodyB = shapeB->body;
            event.isTrigger = false;
            if (b2Contact_IsValid(native.contactId)) {
                const b2ContactData data = b2Contact_GetData(native.contactId);
                const b2Manifold& manifold = data.manifold;
                event.normal = FromB2Direction(manifold.normal);
                if (manifold.pointCount > 0) {
                    float impulse = 0.0f;
                    float minSeparation = manifold.points[0].separation;
                    for (int p = 0; p < manifold.pointCount; ++p) {
                        impulse += manifold.points[p].totalNormalImpulse;
                        minSeparation =
                            std::min(minSeparation, manifold.points[p].separation);
                    }
                    event.impulse = FromB2Length(impulse);
                    event.depth = std::max(0.0f, FromB2Length(-minSeparation));
                    const b2Pos center = b2Body_GetWorldCenter(shapeA->bodyId);
                    event.point = FromB2Pos(b2OffsetPos(center, manifold.points[0].anchorA));
                }
            }
            pendingEvents.push_back(event);
        }

        // trigger（sensor）事件走独立缓冲：语义与普通接触一致，只是无碰撞响应。
        b2SensorEvents sensorEvents = b2World_GetSensorEvents(worldId);
        for (int i = 0; i < sensorEvents.endCount; ++i) {
            const b2SensorEndTouchEvent& native = sensorEvents.endEvents[i];
            const ShapeRecord* sensor = ResolveShape(native.sensorShapeId);
            const ShapeRecord* visitor = ResolveShape(native.visitorShapeId);
            if (sensor == nullptr || visitor == nullptr) {
                continue;
            }
            if (activeContacts.erase(MakeContactKey(sensor->handle, visitor->handle, true)) ==
                0) {
                continue;
            }
            PhysicsEvent2D event;
            event.kind = PhysicsEvent2D::Kind::End;
            event.bodyA = sensor->body;
            event.bodyB = visitor->body;
            event.isTrigger = true;
            pendingEvents.push_back(event);
        }
        for (int i = 0; i < sensorEvents.beginCount; ++i) {
            const b2SensorBeginTouchEvent& native = sensorEvents.beginEvents[i];
            const ShapeRecord* sensor = ResolveShape(native.sensorShapeId);
            const ShapeRecord* visitor = ResolveShape(native.visitorShapeId);
            if (sensor == nullptr || visitor == nullptr) {
                continue;
            }
            if (!activeContacts
                     .emplace(MakeContactKey(sensor->handle, visitor->handle, true),
                              ContactBodies{sensor->body, visitor->body})
                     .second) {
                continue;
            }
            PhysicsEvent2D event;
            event.kind = PhysicsEvent2D::Kind::Begin;
            event.bodyA = sensor->body;
            event.bodyB = visitor->body;
            event.isTrigger = true;
            pendingEvents.push_back(event);
        }
    }
};

Box2DWorld2D::Box2DWorld2D() : Box2DWorld2D(PhysicsSettings2D{}) {}

Box2DWorld2D::Box2DWorld2D(const PhysicsSettings2D& settings) {
    EnsureBox2DAllocator();
    g_Box2DWorldCount.fetch_add(1, std::memory_order_relaxed);
    m_Impl = std::make_unique<Impl>(settings);
}

Box2DWorld2D::~Box2DWorld2D() {
    m_Impl.reset();
    const int remaining = g_Box2DWorldCount.fetch_sub(1, std::memory_order_relaxed) - 1;
    if (remaining == 0) {
        const size_t byteCount = b2GetByteCount();
        const long long live = g_Box2DLiveBytes.load(std::memory_order_relaxed);
        const unsigned long long allocs =
            g_Box2DAllocCount.load(std::memory_order_relaxed);
        const unsigned long long frees = g_Box2DFreeCount.load(std::memory_order_relaxed);
        if (byteCount == 0 && live == 0 && allocs == frees) {
            GS_LOG_INFO("Box2DWorld2D: 内存释放检查通过（allocs={} frees={} live=0 bytes，"
                        "b2GetByteCount=0）",
                        allocs, frees);
        } else {
            GS_LOG_WARN("Box2DWorld2D: 内存释放检查失败（allocs={} frees={} live={} bytes，"
                        "b2GetByteCount={}）",
                        allocs, frees, live, byteCount);
        }
    }
}

BodyHandle Box2DWorld2D::CreateBody(const BodyDesc2D& desc) {
    if (m_Impl == nullptr || !b2World_IsValid(m_Impl->worldId)) {
        return BodyHandle{};
    }
    if (!FiniteVec2(desc.position) || !FiniteVec2(desc.linearVelocity) ||
        !std::isfinite(desc.radians) || !std::isfinite(desc.angularVelocity) ||
        !std::isfinite(desc.linearDamping) || !std::isfinite(desc.angularDamping) ||
        !std::isfinite(desc.gravityScale) || !std::isfinite(desc.mass) ||
        desc.linearDamping < 0.0f || desc.angularDamping < 0.0f) {
        GS_LOG_WARN("Box2DWorld2D: CreateBody 参数非法（含非有限值或负阻尼），拒绝创建");
        return BodyHandle{};
    }

    b2BodyDef def = b2DefaultBodyDef();
    switch (desc.type) {
        case BodyType::Static:
            def.type = b2_staticBody;
            break;
        case BodyType::Dynamic:
            def.type = b2_dynamicBody;
            break;
        case BodyType::Kinematic:
            def.type = b2_kinematicBody;
            break;
    }
    def.position = ToB2Pos(desc.position);
    def.rotation = ToB2Rotation(desc.radians);
    def.linearVelocity = ToB2Linear(desc.linearVelocity);
    def.angularVelocity = desc.angularVelocity;
    def.linearDamping = desc.linearDamping;
    def.angularDamping = desc.angularDamping;
    def.gravityScale = desc.gravityScale;
    def.isBullet = desc.bullet;
    def.motionLocks.linearX = desc.lockLinearX;
    def.motionLocks.linearY = desc.lockLinearY;
    def.motionLocks.angularZ = desc.fixedRotation;

    const b2BodyId bodyId = b2CreateBody(m_Impl->worldId, &def);
    if (!b2Body_IsValid(bodyId)) {
        GS_LOG_ERROR("Box2DWorld2D: b2CreateBody 失败");
        return BodyHandle{};
    }

    Impl::BodyRecord record;
    record.bodyId = bodyId;
    if (std::isfinite(desc.mass) && desc.mass > 0.0f) {
        record.explicitMass = desc.mass;
    }
    const BodyHandle handle = m_Impl->bodies.Create(std::move(record));
    b2Body_SetUserData(bodyId, HandleToUserData(handle));
    return handle;
}

void Box2DWorld2D::DestroyBody(BodyHandle body) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        return;
    }
    const b2BodyId nativeBodyId = record->bodyId;
    const std::vector<ShapeId> ownedShapes = record->shapes;
    const std::vector<JointHandle> ownedJoints = record->joints;

    for (const ShapeId shape : ownedShapes) {
        m_Impl->RemoveShapeContacts(shape);
    }
    for (const JointHandle joint : ownedJoints) {
        m_Impl->DestroyJointInternal(joint);
    }
    if (b2Body_IsValid(nativeBodyId)) {
        b2DestroyBody(nativeBodyId); // 原生形状随之销毁
    }
    for (const ShapeId shape : ownedShapes) {
        m_Impl->shapes.Destroy(shape);
    }
    m_Impl->bodies.Destroy(body);
}

ShapeId Box2DWorld2D::AddShape(BodyHandle body, const ShapeDesc2D& shape) {
    if (m_Impl == nullptr || !b2World_IsValid(m_Impl->worldId)) {
        return ShapeId{};
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        GS_LOG_WARN("Box2DWorld2D: AddShape 收到无效刚体句柄");
        return ShapeId{};
    }
    if (!ValidateShapeDesc(shape)) {
        GS_LOG_WARN("Box2DWorld2D: 形状 '{}' 数据非法（尺寸非正/非凸多边形/退化顶点），已拒绝",
                    ShapeTypeName(shape.type));
        return ShapeId{};
    }

    b2ShapeDef def = b2DefaultShapeDef();
    def.density = shape.density;
    def.material.friction = shape.friction;
    def.material.restitution = shape.restitution;
    def.filter.categoryBits = shape.filter.layer;
    def.filter.maskBits = shape.filter.mask;
    def.isSensor = shape.isTrigger;
    // 普通接触与 sensor 事件都打开：Box2D v3 要求事件双方都置位，
    // 代价仅是多写事件缓冲，保证 trigger/非 trigger 都能收到 enter/exit。
    def.enableSensorEvents = true;
    def.enableContactEvents = true;

    const b2BodyId bodyId = record->bodyId;
    b2ShapeId nativeShapeId{};
    switch (shape.type) {
        case ShapeType2D::Box: {
            const b2Polygon polygon = b2MakeOffsetBox(
                ToB2Length(shape.halfExtents.x), ToB2Length(shape.halfExtents.y),
                ToB2Linear(shape.offset), ToB2Rotation(shape.radians));
            nativeShapeId = b2CreatePolygonShape(bodyId, &def, &polygon);
            break;
        }
        case ShapeType2D::Circle: {
            b2Circle circle{};
            circle.center = ToB2Linear(shape.offset);
            circle.radius = ToB2Length(shape.radius);
            nativeShapeId = b2CreateCircleShape(bodyId, &def, &circle);
            break;
        }
        case ShapeType2D::Capsule: {
            const float halfSegment =
                std::max(shape.height - 2.0f * shape.radius, 0.0f) * 0.5f;
            const glm::vec2 axis = Rotate2D(glm::vec2{0.0f, halfSegment}, shape.radians);
            b2Capsule capsule{};
            capsule.center1 = ToB2Linear(shape.offset - axis);
            capsule.center2 = ToB2Linear(shape.offset + axis);
            capsule.radius = ToB2Length(shape.radius);
            nativeShapeId = b2CreateCapsuleShape(bodyId, &def, &capsule);
            break;
        }
        case ShapeType2D::Polygon: {
            b2Vec2 points[ShapeDesc2D::kMaxPolygonVertices]{};
            for (u8 i = 0; i < shape.vertexCount; ++i) {
                points[i] = ToB2Linear(shape.vertices[i]);
            }
            const b2Hull hull = b2ComputeHull(points, shape.vertexCount);
            if (hull.count != shape.vertexCount || !b2ValidateHull(&hull)) {
                GS_LOG_WARN("Box2DWorld2D: 多边形非凸或顶点退化，已拒绝");
                return ShapeId{};
            }
            const b2Polygon polygon = b2MakeOffsetPolygon(
                &hull, ToB2Linear(shape.offset), ToB2Rotation(shape.radians));
            nativeShapeId = b2CreatePolygonShape(bodyId, &def, &polygon);
            break;
        }
    }
    if (!b2Shape_IsValid(nativeShapeId)) {
        GS_LOG_WARN("Box2DWorld2D: b2Create*Shape 失败（尺寸非法？）");
        return ShapeId{};
    }

    Impl::ShapeRecord shapeRecord;
    shapeRecord.shapeId = nativeShapeId;
    shapeRecord.body = body;
    shapeRecord.bodyId = bodyId;
    const ShapeId shapeHandle = m_Impl->shapes.Create(shapeRecord);
    if (Impl::ShapeRecord* stored = m_Impl->shapes.Get(shapeHandle); stored != nullptr) {
        stored->handle = shapeHandle;
    }
    b2Shape_SetUserData(nativeShapeId, HandleToUserData(shapeHandle));
    record = m_Impl->bodies.Get(body); // shapes.Create 不影响 bodies，但保持指针新鲜
    if (record != nullptr) {
        record->shapes.push_back(shapeHandle);
        m_Impl->ApplyMassOverride(*record);
    }
    WakeIfDynamic(bodyId);
    return shapeHandle;
}

void Box2DWorld2D::RemoveShape(BodyHandle body, ShapeId shape) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::ShapeRecord* record = m_Impl->shapes.Get(shape);
    if (record == nullptr || record->body != body) {
        return;
    }
    const b2ShapeId nativeShapeId = record->shapeId;
    const b2BodyId bodyId = record->bodyId;
    m_Impl->RemoveShapeContacts(shape);
    if (b2Shape_IsValid(nativeShapeId)) {
        b2DestroyShape(nativeShapeId, true);
    }
    if (Impl::BodyRecord* bodyRecord = m_Impl->bodies.Get(body); bodyRecord != nullptr) {
        auto& owned = bodyRecord->shapes;
        owned.erase(std::remove(owned.begin(), owned.end(), shape), owned.end());
        m_Impl->ApplyMassOverride(*bodyRecord);
    }
    m_Impl->shapes.Destroy(shape);
    WakeIfDynamic(bodyId);
}

void Box2DWorld2D::SetTransform(BodyHandle body, const glm::vec2& position, float radians) {
    if (m_Impl == nullptr || !FiniteVec2(position) || !std::isfinite(radians)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_SetTransform(record->bodyId, ToB2Pos(position), ToB2Rotation(radians));
    WakeIfDynamic(record->bodyId);
}

BodyState2D Box2DWorld2D::GetState(BodyHandle body) const {
    BodyState2D state;
    if (m_Impl == nullptr) {
        return state;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return state;
    }
    state.position = FromB2Pos(b2Body_GetPosition(record->bodyId));
    state.radians = FromB2Rotation(b2Body_GetRotation(record->bodyId));
    state.linearVelocity = FromB2Linear(b2Body_GetLinearVelocity(record->bodyId));
    state.angularVelocity = b2Body_GetAngularVelocity(record->bodyId);
    return state;
}

void Box2DWorld2D::SetBodyType(BodyHandle body, BodyType type) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2BodyType nativeType = b2_staticBody;
    switch (type) {
        case BodyType::Static:
            nativeType = b2_staticBody;
            break;
        case BodyType::Dynamic:
            nativeType = b2_dynamicBody;
            break;
        case BodyType::Kinematic:
            nativeType = b2_kinematicBody;
            break;
    }
    b2Body_SetType(record->bodyId, nativeType);
    m_Impl->ApplyMassOverride(*record);
    WakeIfDynamic(record->bodyId);
}

void Box2DWorld2D::SetGravityScale(BodyHandle body, float gravityScale) {
    if (m_Impl == nullptr || !std::isfinite(gravityScale)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_SetGravityScale(record->bodyId, gravityScale);
    WakeIfDynamic(record->bodyId);
}

void Box2DWorld2D::SetLinearDamping(BodyHandle body, float damping) {
    if (m_Impl == nullptr || !std::isfinite(damping) || damping < 0.0f) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_SetLinearDamping(record->bodyId, damping);
    WakeIfDynamic(record->bodyId);
}

void Box2DWorld2D::SetAngularDamping(BodyHandle body, float damping) {
    if (m_Impl == nullptr || !std::isfinite(damping) || damping < 0.0f) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_SetAngularDamping(record->bodyId, damping);
    WakeIfDynamic(record->bodyId);
}

void Box2DWorld2D::SetMotionLocks(BodyHandle body, bool lockLinearX, bool lockLinearY,
                                  bool lockRotation) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2MotionLocks locks{};
    locks.linearX = lockLinearX;
    locks.linearY = lockLinearY;
    locks.angularZ = lockRotation;
    b2Body_SetMotionLocks(record->bodyId, locks);
    m_Impl->ApplyMassOverride(*record);
    WakeIfDynamic(record->bodyId);
}

void Box2DWorld2D::SetBullet(BodyHandle body, bool bullet) {
    if (m_Impl == nullptr) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_SetBullet(record->bodyId, bullet);
}

void Box2DWorld2D::SetMass(BodyHandle body, float mass) {
    if (m_Impl == nullptr || !std::isfinite(mass)) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    if (mass <= 0.0f) {
        record->explicitMass = 0.0f;
        b2Body_UpdateMassFromShapes(record->bodyId);
    } else {
        record->explicitMass = mass;
        m_Impl->ApplyMassOverride(*record);
    }
    WakeIfDynamic(record->bodyId);
}

float Box2DWorld2D::GetMass(BodyHandle body) const {
    if (m_Impl == nullptr) {
        return 0.0f;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return 0.0f;
    }
    return b2Body_GetMass(record->bodyId);
}

void Box2DWorld2D::SetLinearVelocity(BodyHandle body, const glm::vec2& velocity) {
    if (m_Impl == nullptr || !FiniteVec2(velocity)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_SetLinearVelocity(record->bodyId, ToB2Linear(velocity));
    WakeIfDynamic(record->bodyId);
}

void Box2DWorld2D::SetAngularVelocity(BodyHandle body, float radiansPerSecond) {
    if (m_Impl == nullptr || !std::isfinite(radiansPerSecond)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_SetAngularVelocity(record->bodyId, radiansPerSecond);
    WakeIfDynamic(record->bodyId);
}

void Box2DWorld2D::AddForce(BodyHandle body, const glm::vec2& force) {
    if (m_Impl == nullptr || !FiniteVec2(force)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_ApplyForceToCenter(record->bodyId, ToB2Linear(force), true);
}

void Box2DWorld2D::AddForceAtPoint(BodyHandle body, const glm::vec2& force,
                                   const glm::vec2& worldPoint) {
    if (m_Impl == nullptr || !FiniteVec2(force) || !FiniteVec2(worldPoint)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_ApplyForce(record->bodyId, ToB2Linear(force), ToB2Pos(worldPoint), true);
}

void Box2DWorld2D::AddTorque(BodyHandle body, float torque) {
    if (m_Impl == nullptr || !std::isfinite(torque)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_ApplyTorque(record->bodyId, ToB2Torque(torque), true);
}

void Box2DWorld2D::AddImpulse(BodyHandle body, const glm::vec2& impulse) {
    if (m_Impl == nullptr || !FiniteVec2(impulse)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_ApplyLinearImpulseToCenter(record->bodyId, ToB2Linear(impulse), true);
}

void Box2DWorld2D::AddImpulseAtPoint(BodyHandle body, const glm::vec2& impulse,
                                     const glm::vec2& worldPoint) {
    if (m_Impl == nullptr || !FiniteVec2(impulse) || !FiniteVec2(worldPoint)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_ApplyLinearImpulse(record->bodyId, ToB2Linear(impulse), ToB2Pos(worldPoint), true);
}

void Box2DWorld2D::AddAngularImpulse(BodyHandle body, float impulse) {
    if (m_Impl == nullptr || !std::isfinite(impulse)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_ApplyAngularImpulse(record->bodyId, ToB2Torque(impulse), true);
}

void Box2DWorld2D::ClearForces(BodyHandle body) {
    if (m_Impl == nullptr) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2Body_ClearForces(record->bodyId);
}

void Box2DWorld2D::SetKinematicTarget(BodyHandle body, const glm::vec2& position,
                                      float radians) {
    MoveKinematic(body, position, radians, m_Impl != nullptr ? m_Impl->settings.fixedDt : 0.0f);
}

void Box2DWorld2D::MoveKinematic(BodyHandle body, const glm::vec2& position, float radians,
                                 float deltaSeconds) {
    if (m_Impl == nullptr || !FiniteVec2(position) || !std::isfinite(radians) ||
        !std::isfinite(deltaSeconds) || !(deltaSeconds > 0.0f)) {
        return;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || !b2Body_IsValid(record->bodyId)) {
        return;
    }
    b2WorldTransform target{};
    target.p = ToB2Pos(position);
    target.q = ToB2Rotation(radians);
    b2Body_SetTargetTransform(record->bodyId, target, deltaSeconds, true);
}

JointHandle Box2DWorld2D::CreateJoint(const JointDesc2D& desc) {
    if (m_Impl == nullptr || !b2World_IsValid(m_Impl->worldId)) {
        return JointHandle{};
    }
    Impl::BodyRecord* bodyA = m_Impl->bodies.Get(desc.bodyA);
    Impl::BodyRecord* bodyB = m_Impl->bodies.Get(desc.bodyB);
    if (desc.bodyA.IsNull() || desc.bodyB.IsNull() || desc.bodyA == desc.bodyB ||
        bodyA == nullptr || bodyB == nullptr || !b2Body_IsValid(bodyA->bodyId) ||
        !b2Body_IsValid(bodyB->bodyId)) {
        GS_LOG_WARN("Box2DWorld2D: CreateJoint 收到无效或相同的刚体句柄");
        return JointHandle{};
    }
    if (!FiniteVec2(desc.localAnchorA) || !FiniteVec2(desc.localAnchorB) ||
        !std::isfinite(desc.length) || !std::isfinite(desc.hertz) ||
        !std::isfinite(desc.dampingRatio) || !std::isfinite(desc.minLength) ||
        !std::isfinite(desc.maxLength) || !std::isfinite(desc.targetAngle) ||
        !std::isfinite(desc.lowerAngle) || !std::isfinite(desc.upperAngle) ||
        !std::isfinite(desc.maxMotorForce) || !std::isfinite(desc.maxMotorTorque) ||
        !std::isfinite(desc.motorSpeed)) {
        GS_LOG_WARN("Box2DWorld2D: CreateJoint 参数包含非法浮点值");
        return JointHandle{};
    }

    b2Transform localFrameA = b2Transform_identity;
    localFrameA.p = ToB2Linear(desc.localAnchorA);
    b2Transform localFrameB = b2Transform_identity;
    localFrameB.p = ToB2Linear(desc.localAnchorB);

    b2JointId nativeJointId{};
    switch (desc.type) {
        case JointType2D::Distance: {
            b2DistanceJointDef def = b2DefaultDistanceJointDef();
            def.base.bodyIdA = bodyA->bodyId;
            def.base.bodyIdB = bodyB->bodyId;
            def.base.localFrameA = localFrameA;
            def.base.localFrameB = localFrameB;
            def.base.collideConnected = desc.collideConnected;

            float lengthPx = desc.length;
            if (!(lengthPx > 0.0f)) {
                const glm::vec2 posA = FromB2Pos(b2Body_GetPosition(bodyA->bodyId));
                const glm::vec2 posB = FromB2Pos(b2Body_GetPosition(bodyB->bodyId));
                const float rotA = FromB2Rotation(b2Body_GetRotation(bodyA->bodyId));
                const float rotB = FromB2Rotation(b2Body_GetRotation(bodyB->bodyId));
                const glm::vec2 worldA = posA + Rotate2D(desc.localAnchorA, rotA);
                const glm::vec2 worldB = posB + Rotate2D(desc.localAnchorB, rotB);
                lengthPx = glm::length(worldB - worldA);
            }
            lengthPx = std::max(lengthPx, 0.5f);
            def.length = ToB2Length(lengthPx);
            def.enableSpring = desc.enableSpring;
            def.hertz = desc.hertz;
            def.dampingRatio = desc.dampingRatio;
            def.enableLimit = desc.enableLimit;
            def.minLength = ToB2Length(desc.minLength);
            def.maxLength = ToB2Length(desc.maxLength);
            def.enableMotor = desc.enableMotor;
            def.maxMotorForce = ToB2Length(desc.maxMotorForce);
            def.motorSpeed = ToB2Length(desc.motorSpeed);
            nativeJointId = b2CreateDistanceJoint(m_Impl->worldId, &def);
            break;
        }
        case JointType2D::Revolute: {
            b2RevoluteJointDef def = b2DefaultRevoluteJointDef();
            def.base.bodyIdA = bodyA->bodyId;
            def.base.bodyIdB = bodyB->bodyId;
            def.base.localFrameA = localFrameA;
            def.base.localFrameB = localFrameB;
            def.base.collideConnected = desc.collideConnected;
            def.targetAngle = desc.targetAngle;
            def.enableSpring = desc.enableSpring;
            def.hertz = desc.hertz;
            def.dampingRatio = desc.dampingRatio;
            def.enableLimit = desc.enableLimit;
            def.lowerAngle = desc.lowerAngle;
            def.upperAngle = desc.upperAngle;
            def.enableMotor = desc.enableMotor;
            def.maxMotorTorque = ToB2Torque(desc.maxMotorTorque);
            def.motorSpeed = desc.motorSpeed;
            nativeJointId = b2CreateRevoluteJoint(m_Impl->worldId, &def);
            break;
        }
    }
    if (!b2Joint_IsValid(nativeJointId)) {
        GS_LOG_WARN("Box2DWorld2D: 创建关节失败（type={}）",
                    desc.type == JointType2D::Distance ? "distance" : "revolute");
        return JointHandle{};
    }

    Impl::JointRecord jointRecord;
    jointRecord.jointId = nativeJointId;
    jointRecord.bodyA = desc.bodyA;
    jointRecord.bodyB = desc.bodyB;
    const JointHandle jointHandle = m_Impl->joints.Create(jointRecord);
    if (Impl::BodyRecord* record = m_Impl->bodies.Get(desc.bodyA); record != nullptr) {
        record->joints.push_back(jointHandle);
    }
    if (Impl::BodyRecord* record = m_Impl->bodies.Get(desc.bodyB); record != nullptr) {
        record->joints.push_back(jointHandle);
    }
    GS_LOG_INFO("Box2DWorld2D: 创建关节 type={}（joint={}）",
                desc.type == JointType2D::Distance ? "distance" : "revolute",
                jointHandle.index);
    return jointHandle;
}

void Box2DWorld2D::DestroyJoint(JointHandle joint) {
    if (m_Impl == nullptr) {
        return;
    }
    m_Impl->DestroyJointInternal(joint);
}

void Box2DWorld2D::SetGravity(const glm::vec2& gravity) {
    if (m_Impl == nullptr || !b2World_IsValid(m_Impl->worldId) || !FiniteVec2(gravity)) {
        return;
    }
    b2World_SetGravity(m_Impl->worldId, ToB2Position(gravity));
}

void Box2DWorld2D::Step(float fixedDeltaSeconds) {
    if (m_Impl == nullptr || !b2World_IsValid(m_Impl->worldId) ||
        !(fixedDeltaSeconds > 0.0f)) {
        return;
    }
    b2World_Step(m_Impl->worldId, fixedDeltaSeconds, m_Impl->settings.subStepCount);
    m_Impl->CollectEvents();
}

void Box2DWorld2D::DrainEvents(std::vector<PhysicsEvent2D>& out) {
    if (m_Impl == nullptr) {
        return;
    }
    out.insert(out.end(), m_Impl->pendingEvents.begin(), m_Impl->pendingEvents.end());
    m_Impl->pendingEvents.clear();
}

bool Box2DWorld2D::Raycast(const Ray2D& ray, float maxDistance, u32 layerMask,
                           HitInfo2D& out) {
    if (m_Impl == nullptr || !b2World_IsValid(m_Impl->worldId) ||
        !std::isfinite(maxDistance) || !(maxDistance > 0.0f) ||
        !FiniteVec2(ray.origin) || !FiniteVec2(ray.direction)) {
        return false;
    }
    const float directionLength = glm::length(ray.direction);
    if (!(directionLength > 1.0e-6f)) {
        return false;
    }
    const glm::vec2 direction = ray.direction / directionLength;
    b2QueryFilter filter{};
    filter.categoryBits = ~0ull;
    filter.maskBits = static_cast<u64>(layerMask);
    const b2RayResult result = b2World_CastRayClosest(
        m_Impl->worldId, ToB2Pos(ray.origin), ToB2Linear(direction * maxDistance), filter);
    if (!result.hit) {
        return false;
    }
    const Impl::ShapeRecord* shape = m_Impl->ResolveShape(result.shapeId);
    if (shape == nullptr) {
        return false;
    }
    out.body = shape->body;
    out.shape = shape->handle;
    out.point = FromB2Pos(result.point);
    out.normal = FromB2Direction(result.normal);
    out.fraction = result.fraction;
    out.distance = result.fraction * maxDistance;
    return true;
}

usize Box2DWorld2D::Overlap(const ShapeDesc2D& shape, const glm::vec2& position, float radians,
                            u32 layerMask, HitInfo2D* out, usize capacity) {
    if (m_Impl == nullptr || !b2World_IsValid(m_Impl->worldId) || out == nullptr ||
        capacity == 0 || !FiniteVec2(position) || !std::isfinite(radians)) {
        return 0;
    }
    b2ShapeProxy proxy{};
    if (!BuildQueryProxy(shape, radians, proxy)) {
        GS_LOG_WARN("Box2DWorld2D: Overlap 查询形状非法，已拒绝");
        return 0;
    }
    b2QueryFilter filter{};
    filter.categoryBits = ~0ull;
    filter.maskBits = static_cast<u64>(layerMask);

    struct OverlapContext {
        Impl* impl = nullptr;
        glm::vec2 center{0.0f, 0.0f};
        HitInfo2D* out = nullptr;
        usize capacity = 0;
        usize count = 0;
    };
    OverlapContext context;
    context.impl = m_Impl.get();
    context.center = position + Rotate2D(shape.offset, radians);
    context.out = out;
    context.capacity = capacity;

    const auto callback = [](b2ShapeId shapeId, void* rawContext) -> bool {
        auto* ctx = static_cast<OverlapContext*>(rawContext);
        if (ctx->count >= ctx->capacity) {
            return false;
        }
        const Impl::ShapeRecord* record = ctx->impl->ResolveShape(shapeId);
        if (record == nullptr) {
            return true;
        }
        HitInfo2D hit;
        hit.body = record->body;
        hit.shape = record->handle;
        hit.point = FromB2Pos(b2Shape_GetClosestPoint(shapeId, ToB2Pos(ctx->center)));
        const glm::vec2 delta = hit.point - ctx->center;
        const float length = glm::length(delta);
        hit.normal = length > 1.0e-4f ? delta / length : glm::vec2{0.0f, 0.0f};
        hit.distance = 0.0f;
        hit.fraction = 0.0f;
        ctx->out[ctx->count++] = hit;
        return ctx->count < ctx->capacity;
    };
    b2World_OverlapShape(m_Impl->worldId, ToB2Pos(position), &proxy, filter, +callback, &context);
    return context.count;
}

} // namespace gs
