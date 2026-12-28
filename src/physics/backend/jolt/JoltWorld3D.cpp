#include "physics/backend/jolt/JoltWorld3D.h"
#include "physics/backend/jolt/JoltCharacterBridge.h"

#include <Jolt/Jolt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/CollisionGroup.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/EstimateCollisionResponse.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/EmptyShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/SubShapeIDPair.h>
#include <Jolt/Physics/Character/Character.h>
#include <Jolt/Physics/EPhysicsUpdateError.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/ObjectStream/TypeDeclarations.h>

#include "core/Log.h"

namespace gs {

namespace {

constexpr float kQuatEpsilon = 1.0e-6f;

std::mutex g_JoltGlobalMutex;
int g_JoltGlobalRefCount = 0;
std::once_flag g_JoltAllocatorOnce;

// ---- M9.7 分配桥：Jolt 分配函数 → gs 计数与内存释放检查 ----------------------
// 必须在 Factory/RegisterTypes 之前装入（它们自身经 JPH new/Allocate 分配）。
// Free 不带 size，因此每个块前置 32 字节头记录原始指针与请求字节数。
JPH::AlignedAllocateFunction g_JoltOrigAlignedAllocate = nullptr;
JPH::AlignedFreeFunction g_JoltOrigAlignedFree = nullptr;
std::atomic<long long> g_JoltLiveBytes{0};
std::atomic<unsigned long long> g_JoltAllocCount{0};
std::atomic<unsigned long long> g_JoltFreeCount{0};
std::atomic<int> g_JoltWorldCount{0};
std::atomic<bool> g_JoltBadFreeWarned{false};
long long g_JoltGlobalBaselineBytes = 0;

constexpr u64 kJoltAllocMagic = 0x4A6F6C74A11C0017ull;
constexpr size_t kJoltAllocAlignment = 16;

struct JoltAllocHeader {
    void* raw = nullptr;
    size_t size = 0;
    u64 magic = 0;
    u64 pad = 0;
};
static_assert(sizeof(JoltAllocHeader) == 32);

[[nodiscard]] JoltAllocHeader* JoltHeaderOf(void* block) noexcept {
    return reinterpret_cast<JoltAllocHeader*>(static_cast<unsigned char*>(block) -
                                              sizeof(JoltAllocHeader));
}

void JoltTrackLiveAdd(size_t size) noexcept {
    g_JoltAllocCount.fetch_add(1, std::memory_order_relaxed);
    g_JoltLiveBytes.fetch_add(static_cast<long long>(size), std::memory_order_relaxed);
}

void JoltTrackLiveSub(size_t size) noexcept {
    g_JoltFreeCount.fetch_add(1, std::memory_order_relaxed);
    g_JoltLiveBytes.fetch_sub(static_cast<long long>(size), std::memory_order_relaxed);
}

void* JoltTrackedAllocAligned(size_t size, size_t alignment) {
    if (g_JoltOrigAlignedAllocate == nullptr) {
        return nullptr;
    }
    if (size == 0) {
        size = 1;
    }
    const size_t align = alignment < kJoltAllocAlignment ? kJoltAllocAlignment : alignment;
    const size_t total = size + sizeof(JoltAllocHeader) + align;
    void* raw = g_JoltOrigAlignedAllocate(total, align);
    if (raw == nullptr) {
        return nullptr;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(raw) + sizeof(JoltAllocHeader);
    const uintptr_t aligned = (base + (align - 1u)) & ~static_cast<uintptr_t>(align - 1u);
    auto* header = reinterpret_cast<JoltAllocHeader*>(aligned - sizeof(JoltAllocHeader));
    header->raw = raw;
    header->size = size;
    header->magic = kJoltAllocMagic;
    header->pad = 0;
    JoltTrackLiveAdd(size);
    return reinterpret_cast<void*>(aligned);
}

void JoltTrackedFreeAligned(void* block) {
    if (block == nullptr) {
        return;
    }
    JoltAllocHeader* header = JoltHeaderOf(block);
    if (header->magic != kJoltAllocMagic) {
        if (!g_JoltBadFreeWarned.exchange(true, std::memory_order_relaxed)) {
            GS_LOG_ERROR("Jolt: 分配桥收到未知指针的 Free（非本桥分配或重复释放）");
        }
        return;
    }
    void* raw = header->raw;
    const size_t size = header->size;
    header->magic = 0;
    JoltTrackLiveSub(size);
    if (g_JoltOrigAlignedFree != nullptr) {
        g_JoltOrigAlignedFree(raw);
    }
}

void* JoltTrackedAllocate(size_t size) {
    return JoltTrackedAllocAligned(size, kJoltAllocAlignment);
}

void JoltTrackedFree(void* block) {
    JoltTrackedFreeAligned(block);
}

void* JoltTrackedReallocate(void* block, size_t oldSize, size_t newSize) {
    (void)oldSize;
    if (block == nullptr) {
        return JoltTrackedAllocate(newSize);
    }
    if (newSize == 0) {
        JoltTrackedFree(block);
        return nullptr;
    }
    const JoltAllocHeader* header = JoltHeaderOf(block);
    if (header->magic != kJoltAllocMagic) {
        if (!g_JoltBadFreeWarned.exchange(true, std::memory_order_relaxed)) {
            GS_LOG_ERROR("Jolt: 分配桥 Reallocate 收到未知指针");
        }
        return nullptr;
    }
    const size_t oldActual = header->size;
    void* fresh = JoltTrackedAllocate(newSize);
    if (fresh == nullptr) {
        return nullptr;
    }
    std::memcpy(fresh, block, std::min(oldActual, newSize));
    JoltTrackedFree(block);
    return fresh;
}

void* JoltTrackedAlignedAllocate(size_t size, size_t alignment) {
    return JoltTrackedAllocAligned(size, alignment);
}

void JoltTraceBridge(const char* format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    buffer[sizeof(buffer) - 1] = '\0';
    GS_LOG_WARN("Jolt: {}", buffer);
}

#ifdef JPH_ENABLE_ASSERTS
bool JoltAssertBridge(const char* expression, const char* message, const char* file,
                      JPH::uint line) {
    GS_LOG_ERROR("Jolt 断言失败: {}（{}），位置 {}:{}", expression != nullptr ? expression : "?",
                 message != nullptr ? message : "无消息", file != nullptr ? file : "?", line);
    return false; // 只记录，不触发断点/崩溃
}
#endif

void AcquireJoltGlobal() {
    std::lock_guard<std::mutex> lock(g_JoltGlobalMutex);
    if (g_JoltGlobalRefCount == 0) {
        // RegisterDefaultAllocator 无销毁接口且必须在任何 Jolt 分配前执行一次。
        std::call_once(g_JoltAllocatorOnce, []() {
            JPH::RegisterDefaultAllocator();
            g_JoltOrigAlignedAllocate = JPH::AlignedAllocate;
            g_JoltOrigAlignedFree = JPH::AlignedFree;
            JPH::Allocate = &JoltTrackedAllocate;
            JPH::Reallocate = &JoltTrackedReallocate;
            JPH::Free = &JoltTrackedFree;
            JPH::AlignedAllocate = &JoltTrackedAlignedAllocate;
            JPH::AlignedFree = &JoltTrackedFreeAligned;
            GS_LOG_INFO("Jolt: 分配桥已接入 gs 计数（Allocate/Reallocate/Free/Aligned）");
        });
        JPH::Trace = &JoltTraceBridge;
#ifdef JPH_ENABLE_ASSERTS
        JPH::AssertFailed = &JoltAssertBridge;
#endif
        // Factory 必须先于 RegisterTypes 创建（M9.3 复核：RegisterTypes 依赖 sInstance）。
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        g_JoltGlobalBaselineBytes = g_JoltLiveBytes.load(std::memory_order_relaxed);
        GS_LOG_INFO("Jolt: 全局初始化完成（默认分配器 / Factory / RegisterTypes / Trace+断言桥，"
                    "全局常驻 liveBytes={}）",
                    g_JoltGlobalBaselineBytes);
    }
    ++g_JoltGlobalRefCount;
}

void ReleaseJoltGlobal() {
    std::lock_guard<std::mutex> lock(g_JoltGlobalMutex);
    if (g_JoltGlobalRefCount <= 0) {
        return;
    }
    --g_JoltGlobalRefCount;
    if (g_JoltGlobalRefCount == 0) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
        JPH::Trace = nullptr;
#ifdef JPH_ENABLE_ASSERTS
        JPH::AssertFailed = nullptr;
#endif
        g_JoltGlobalBaselineBytes = 0;
        const long long live = g_JoltLiveBytes.load(std::memory_order_relaxed);
        const unsigned long long allocs = g_JoltAllocCount.load(std::memory_order_relaxed);
        const unsigned long long frees = g_JoltFreeCount.load(std::memory_order_relaxed);
        if (live == 0 && allocs == frees) {
            GS_LOG_INFO("Jolt: 全局反初始化完成（类型注册与 Factory 已释放，"
                        "全局内存释放检查通过 allocs={} frees={} live=0）",
                        allocs, frees);
        } else {
            GS_LOG_WARN("Jolt: 全局反初始化完成（类型注册与 Factory 已释放），"
                        "全局内存释放检查失败 allocs={} frees={} live={} bytes",
                        allocs, frees, live);
        }
    }
}

u64 PackHandle(Handle handle) noexcept {
    return (static_cast<u64>(handle.generation) << 32) | static_cast<u64>(handle.index);
}

Handle UnpackHandle(u64 packed) noexcept {
    return Handle{static_cast<u32>(packed & 0xFFFFFFFFull),
                  static_cast<u32>(packed >> 32)};
}

bool FiniteVec3(const glm::vec3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool FiniteQuat(const glm::quat& value) noexcept {
    return std::isfinite(value.w) && std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

bool NormalizeQuat(const glm::quat& in, glm::quat& out) noexcept {
    if (!FiniteQuat(in)) {
        return false;
    }
    const float lengthSquared = glm::dot(in, in);
    if (!(lengthSquared > kQuatEpsilon)) {
        return false;
    }
    out = glm::normalize(in);
    return FiniteQuat(out);
}

JPH::Vec3 ToJoltVec3(const glm::vec3& value) noexcept {
    return JPH::Vec3(value.x, value.y, value.z);
}

template <typename JoltVec>
glm::vec3 ToGlmVec3(const JoltVec& value) noexcept {
    return glm::vec3{static_cast<float>(value.GetX()), static_cast<float>(value.GetY()),
                     static_cast<float>(value.GetZ())};
}

JPH::Quat ToJoltQuat(const glm::quat& value) noexcept {
    return JPH::Quat(value.x, value.y, value.z, value.w);
}

glm::quat ToGlmQuat(const JPH::Quat& value) noexcept {
    return glm::quat{value.GetW(), value.GetX(), value.GetY(), value.GetZ()};
}

JPH::RVec3 ToJoltRVec3(const glm::vec3& value) noexcept {
    return JPH::RVec3(value.x, value.y, value.z);
}

JPH::EMotionType ToJoltMotionType(BodyType type) noexcept {
    switch (type) {
        case BodyType::Static:
            return JPH::EMotionType::Static;
        case BodyType::Dynamic:
            return JPH::EMotionType::Dynamic;
        case BodyType::Kinematic:
            return JPH::EMotionType::Kinematic;
    }
    return JPH::EMotionType::Static;
}

const char* ShapeTypeName(ShapeType3D type) noexcept {
    switch (type) {
        case ShapeType3D::Box:
            return "box";
        case ShapeType3D::Sphere:
            return "sphere";
        case ShapeType3D::Capsule:
            return "capsule";
        case ShapeType3D::Cylinder:
            return "cylinder";
        case ShapeType3D::Plane:
            return "plane";
        case ShapeType3D::Mesh:
            return "mesh";
        case ShapeType3D::ConcaveMesh:
            return "concave_mesh";
    }
    return "box";
}

} // namespace

// M9.7：宿主可持有进程级后端全局引用（SceneManager 跨场景切换时保活），
// 避免最后一个世界销毁触发 UnregisterTypes / delete Factory 后下个场景又重建。
void RetainPhysicsBackendGlobals() {
    AcquireJoltGlobal();
}

void ReleasePhysicsBackendGlobals() {
    ReleaseJoltGlobal();
}

// §4.4 碰撞过滤：layer 放在 GroupID、mask 放在 SubGroupID，
// 两体碰撞条件 = (A.layer & B.mask) && (B.layer & A.mask)。
// RTTI 声明/实现只为本文件内可实例化 GroupFilter（Jolt 要求 SerializableObject）。
class LayerMaskGroupFilter final : public JPH::GroupFilter {
    JPH_DECLARE_SERIALIZABLE_VIRTUAL(JPH_EXPORT, LayerMaskGroupFilter)

public:
    LayerMaskGroupFilter() = default;

    bool CanCollide(const JPH::CollisionGroup& group1,
                    const JPH::CollisionGroup& group2) const override {
        return (group1.GetGroupID() & group2.GetSubGroupID()) != 0 &&
               (group2.GetGroupID() & group1.GetSubGroupID()) != 0;
    }
};

JPH_IMPLEMENT_SERIALIZABLE_VIRTUAL(LayerMaskGroupFilter) {
    JPH_ADD_BASE_CLASS(LayerMaskGroupFilter, JPH::GroupFilter)
}

namespace {

// 查询过滤：与 2D 口径一致——命中条件 (body.layer & layerMask) && body.mask != 0。
// 用一个"层全开、mask=layerMask"的合成查询组，通过同一套 LayerMaskGroupFilter 判定。
class QueryLayerMaskBodyFilter final : public JPH::BodyFilter {
public:
    QueryLayerMaskBodyFilter(u32 layerMask, BodyHandle ignoreBody)
        : mQueryGroup(nullptr, 0xFFFFFFFFu, layerMask),
          mIgnorePacked(ignoreBody.IsNull() ? 0ull : PackHandle(ignoreBody)) {}

    bool ShouldCollideLocked(const JPH::Body& body) const override {
        if (mIgnorePacked != 0ull && body.GetUserData() == mIgnorePacked) {
            return false;
        }
        return body.GetCollisionGroup().CanCollide(mQueryGroup);
    }

private:
    JPH::CollisionGroup mQueryGroup;
    u64 mIgnorePacked = 0ull;
};

// 角色查询过滤（M9.6，与 2D 角色探测口径一致）：
//   跳过传感器与自身；命中条件 = (body.layer & (角色mask & ~角色layer)) 且
//   (body.mask & 角色layer)。剔除角色 layer 位用于排除同层其他角色本体。
class CharacterQueryBodyFilter final : public JPH::BodyFilter {
public:
    CharacterQueryBodyFilter(u32 layer, u32 mask, u64 ignorePacked)
        : mQueryLayerMask(mask & ~layer), mRequiredMask(layer), mIgnorePacked(ignorePacked) {}

    bool ShouldCollideLocked(const JPH::Body& body) const override {
        if (body.IsSensor()) {
            return false;
        }
        if (mIgnorePacked != 0ull && body.GetUserData() == mIgnorePacked) {
            return false;
        }
        const JPH::CollisionGroup& group = body.GetCollisionGroup();
        return (group.GetGroupID() & mQueryLayerMask) != 0 &&
               (group.GetSubGroupID() & mRequiredMask) != 0;
    }

private:
    u32 mQueryLayerMask = 0;
    u32 mRequiredMask = 0;
    u64 mIgnorePacked = 0ull;
};

} // namespace

struct JoltWorld3D::Impl {
    struct Listener final : JPH::ContactListener {
        explicit Listener(Impl* inOwner) : owner(inOwner) {}

        void OnContactAdded(const JPH::Body& body1, const JPH::Body& body2,
                            const JPH::ContactManifold& manifold,
                            JPH::ContactSettings& settings) override;
        void OnContactRemoved(const JPH::SubShapeIDPair& pair) override;

        Impl* owner = nullptr;
    };

    struct BodyRecord {
        JPH::BodyID id;
        BodyType type = BodyType::Static;
        ShapeId activeShape{};
        bool isTrigger = false;
        bool hasKinematicTarget = false;
        glm::vec3 kinematicPosition{0.0f, 0.0f, 0.0f};
        glm::quat kinematicRotation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    struct ShapeRecord {
        BodyHandle body{};
        JPH::ShapeRefC shape;
    };

    struct ContactRecord {
        BodyHandle bodyA{};
        BodyHandle bodyB{};
        bool isTrigger = false;
        // 休眠期间 Jolt 丢弃接触流形时置位；唤醒/形状变更后按几何重检补发 Exit。
        bool sleepSuspended = false;
    };

    // 声明顺序即构造顺序：层表/过滤器必须先于 PhysicsSystem 构造，且比它活得久。
    JPH::BroadPhaseLayerInterfaceTable broadPhaseLayerInterface{1, 1};
    JPH::ObjectLayerPairFilterTable objectLayerPairFilter{1};
    // 依赖 pair filter 当前内容在构造时烘焙碰撞位表 → 必须在 EnableCollision 之后构造。
    std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilterTable> objectVsBroadPhaseLayerFilter;
    // 所有刚体共享的 layer/mask 过滤器；必须比 PhysicsSystem 和全部刚体活得久。
    JPH::RefConst<JPH::GroupFilter> groupFilter;

    // ContactListener 必须在 PhysicsSystem 之前声明（PhysicsSystem 只存裸指针）。
    Listener listener{this};

    std::unique_ptr<JPH::TempAllocatorImpl> tempAllocator;
    std::unique_ptr<JPH::JobSystemSingleThreaded> jobSystem;
    std::unique_ptr<JPH::PhysicsSystem> physicsSystem;
    JPH::ShapeRefC emptyShape;

    PhysicsSettings3D settings;
    SlotMap<BodyRecord> bodies;
    SlotMap<ShapeRecord> shapes;
    std::unordered_map<JPH::SubShapeIDPair, ContactRecord> activeContacts;
    std::vector<PhysicsEvent3D> pendingEvents;

    explicit Impl(const PhysicsSettings3D& inSettings) : settings(inSettings) {
        // 默认表里所有层对都不碰撞；M9 只有单层 (0,0)，显式打开。
        objectLayerPairFilter.EnableCollision(0, 0);
        groupFilter = new LayerMaskGroupFilter();
        objectVsBroadPhaseLayerFilter =
            std::make_unique<JPH::ObjectVsBroadPhaseLayerFilterTable>(
                broadPhaseLayerInterface, 1, objectLayerPairFilter, 1);

        tempAllocator = std::make_unique<JPH::TempAllocatorImpl>(10 * 1024 * 1024);
        jobSystem = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
        physicsSystem = std::make_unique<JPH::PhysicsSystem>();
        physicsSystem->Init(settings.maxBodies, 0, settings.maxBodyPairs,
                            settings.maxContactConstraints, broadPhaseLayerInterface,
                            *objectVsBroadPhaseLayerFilter, objectLayerPairFilter);
        physicsSystem->SetGravity(ToJoltVec3(settings.gravity));
        physicsSystem->SetContactListener(&listener);

        // 空形状用于"尚未挂形状"的刚体占位：Jolt 动态体要求质量 > 0，
        // 建体时配合质量覆盖 1kg，AddShape 再替换为真实形状并重算质量。
        emptyShape = JPH::ShapeRefC(new JPH::EmptyShape());
    }

    ~Impl() {
        if (physicsSystem != nullptr) {
            JPH::BodyInterface& bodyInterface = physicsSystem->GetBodyInterface();
            bodies.ForEach([&](BodyRecord& record) {
                if (!record.id.IsInvalid()) {
                    bodyInterface.RemoveBody(record.id);
                    bodyInterface.DestroyBody(record.id);
                }
            });
        }
        bodies.Clear();
        shapes.Clear();
        activeContacts.clear();
        pendingEvents.clear();
        physicsSystem.reset();
        jobSystem.reset();
        tempAllocator.reset();
        emptyShape = JPH::ShapeRefC();
    }

    JPH::ShapeRefC BuildShape(const ShapeDesc3D& shape, const char* context) const {
        glm::quat shapeRotation;
        if (!NormalizeQuat(shape.rotation, shapeRotation)) {
            GS_LOG_WARN("JoltWorld3D: {} 形状 '{}' 旋转四元数非法，已拒绝", context,
                        ShapeTypeName(shape.type));
            return {};
        }
        const float density =
            shape.density > 0.0f
                ? shape.density
                : (settings.defaultDensity > 0.0f ? settings.defaultDensity : 1.0f);
        const auto finishResult = [&](const JPH::ShapeSettings::ShapeResult& result,
                                      const char* label) -> JPH::ShapeRefC {
            if (result.HasError()) {
                GS_LOG_WARN("JoltWorld3D: {} {} 形状创建失败：{}", context, label,
                            result.GetError().c_str());
                return {};
            }
            return JPH::ShapeRefC(result.Get());
        };

        JPH::ShapeRefC inner;
        switch (shape.type) {
            case ShapeType3D::Box: {
                auto* box = new JPH::BoxShape(ToJoltVec3(shape.halfExtents));
                box->SetDensity(density);
                inner = JPH::ShapeRefC(box);
                break;
            }
            case ShapeType3D::Sphere: {
                auto* sphere = new JPH::SphereShape(shape.radius);
                sphere->SetDensity(density);
                inner = JPH::ShapeRefC(sphere);
                break;
            }
            case ShapeType3D::Capsule: {
                const float halfSegment = std::max(shape.height * 0.5f - shape.radius, 0.0f);
                JPH::CapsuleShapeSettings capsuleSettings(halfSegment, shape.radius);
                capsuleSettings.mDensity = density;
                inner = finishResult(capsuleSettings.Create(), "capsule");
                if (!inner) {
                    return {};
                }
                break;
            }
            case ShapeType3D::Cylinder: {
                const float halfHeight = shape.height * 0.5f;
                const float convexRadius =
                    std::min(JPH::cDefaultConvexRadius,
                             0.25f * std::min(shape.radius, halfHeight));
                JPH::CylinderShapeSettings cylinderSettings(halfHeight, shape.radius,
                                                            convexRadius);
                cylinderSettings.mDensity = density;
                inner = finishResult(cylinderSettings.Create(), "cylinder");
                if (!inner) {
                    return {};
                }
                break;
            }
            case ShapeType3D::Plane: {
                const JPH::Vec3 normal = ToJoltVec3(shape.planeNormal).Normalized();
                JPH::PlaneShapeSettings planeSettings(JPH::Plane(normal, -shape.planeDistance));
                inner = finishResult(planeSettings.Create(), "plane");
                if (!inner) {
                    return {};
                }
                break;
            }
            case ShapeType3D::Mesh: {
                if (shape.meshVertices == nullptr || shape.meshVertexCount < 4) {
                    GS_LOG_WARN("JoltWorld3D: {} mesh 顶点数据为空或少于 4 个，已拒绝", context);
                    return {};
                }
                std::vector<JPH::Vec3> points;
                points.reserve(static_cast<size_t>(shape.meshVertexCount));
                for (u32 i = 0; i < shape.meshVertexCount; ++i) {
                    points.push_back(ToJoltVec3(shape.meshVertices[i]));
                }
                JPH::ConvexHullShapeSettings hullSettings(points.data(),
                                                          static_cast<int>(points.size()));
                hullSettings.mDensity = density;
                inner = finishResult(hullSettings.Create(), "mesh");
                if (!inner) {
                    return {};
                }
                break;
            }
            case ShapeType3D::ConcaveMesh: {
                if (shape.meshVertices == nullptr || shape.meshIndices == nullptr ||
                    shape.meshVertexCount < 3 || shape.meshTriangleCount < 1) {
                    GS_LOG_WARN("JoltWorld3D: {} concave_mesh 顶点/索引数据为空或不足，已拒绝",
                                context);
                    return {};
                }
                JPH::VertexList vertices;
                vertices.reserve(shape.meshVertexCount);
                for (u32 i = 0; i < shape.meshVertexCount; ++i) {
                    const glm::vec3& v = shape.meshVertices[i];
                    vertices.push_back(JPH::Float3(v.x, v.y, v.z));
                }
                const u64 indexCount = static_cast<u64>(shape.meshTriangleCount) * 3ull;
                if (indexCount > 0xFFFFFFFFull) {
                    GS_LOG_WARN("JoltWorld3D: {} concave_mesh 索引数量溢出，已拒绝", context);
                    return {};
                }
                JPH::IndexedTriangleList triangles;
                triangles.reserve(shape.meshTriangleCount);
                for (u32 i = 0; i < shape.meshTriangleCount; ++i) {
                    const u64 base = static_cast<u64>(i) * 3ull;
                    triangles.push_back(JPH::IndexedTriangle(
                        static_cast<JPH::uint32>(shape.meshIndices[base + 0u]),
                        static_cast<JPH::uint32>(shape.meshIndices[base + 1u]),
                        static_cast<JPH::uint32>(shape.meshIndices[base + 2u])));
                }
                JPH::MeshShapeSettings meshSettings(std::move(vertices), std::move(triangles));
                inner = finishResult(meshSettings.Create(), "concave_mesh");
                if (!inner) {
                    return {};
                }
                break;
            }
        }
        if (!inner) {
            return {};
        }

        const bool hasOffset = glm::length(shape.offset) > 1.0e-6f;
        const bool hasRotation = std::fabs(shapeRotation.x) + std::fabs(shapeRotation.y) +
                                     std::fabs(shapeRotation.z) >
                                 1.0e-6f;
        if (!hasOffset && !hasRotation) {
            return inner;
        }
        return JPH::ShapeRefC(new JPH::RotatedTranslatedShape(
            ToJoltVec3(shape.offset), ToJoltQuat(shapeRotation), inner.GetPtr()));
    }

    // 唤醒与 bodyId 存在活动接触记录的全部动态邻体（形状/过滤/传感器状态变化时用）。
    void WakeContactPartners(const JPH::BodyID& bodyId) {
        if (bodyId.IsInvalid() || activeContacts.empty()) {
            return;
        }
        const JPH::BodyLockInterfaceNoLock& noLock = physicsSystem->GetBodyLockInterfaceNoLock();
        std::vector<JPH::BodyID> toWake;
        for (const auto& [pair, record] : activeContacts) {
            (void)record;
            JPH::BodyID partner;
            if (pair.GetBody1ID() == bodyId) {
                partner = pair.GetBody2ID();
            } else if (pair.GetBody2ID() == bodyId) {
                partner = pair.GetBody1ID();
            } else {
                continue;
            }
            const JPH::Body* body = noLock.TryGetBody(partner);
            if (body != nullptr && !body->IsStatic() && !body->IsActive() &&
                std::find(toWake.begin(), toWake.end(), partner) == toWake.end()) {
                toWake.push_back(partner);
            }
        }
        JPH::BodyInterface& bodyInterface = physicsSystem->GetBodyInterface();
        for (const JPH::BodyID& id : toWake) {
            bodyInterface.ActivateBody(id);
        }
    }

    // 传感器瞬移时可能跨过处于休眠的刚体（休眠刚体不参与宽阶段配对，无法自动收到 Begin），
    // 这里唤醒新旧包围盒范围内的休眠动态体，让接触在下一步自然重建。
    void WakeSleepingBodiesInBounds(const JPH::AABox& bounds) {
        const JPH::BodyLockInterfaceNoLock& noLock = physicsSystem->GetBodyLockInterfaceNoLock();
        std::vector<JPH::BodyID> toWake;
        bodies.ForEach([&](BodyRecord& record) {
            if (record.type != BodyType::Dynamic || record.id.IsInvalid()) {
                return;
            }
            const JPH::Body* body = noLock.TryGetBody(record.id);
            if (body != nullptr && !body->IsActive() && body->GetWorldSpaceBounds().Overlaps(bounds)) {
                toWake.push_back(record.id);
            }
        });
        JPH::BodyInterface& bodyInterface = physicsSystem->GetBodyInterface();
        for (const JPH::BodyID& id : toWake) {
            bodyInterface.ActivateBody(id);
        }
    }

    // 两个刚体当前是否还有几何重叠（不经过宽阶段/接触缓存，用于复核休眠期间被丢弃的接触）。
    bool BodiesOverlap(const JPH::BodyID& idA, const JPH::BodyID& idB) const {
        if (idA.IsInvalid() || idB.IsInvalid() || idA == idB) {
            return false;
        }
        const JPH::BodyLockInterface& lockInterface = physicsSystem->GetBodyLockInterface();
        JPH::ShapeRefC shapeA;
        JPH::ShapeRefC shapeB;
        JPH::Mat44 transformA = JPH::Mat44::sIdentity();
        JPH::Mat44 transformB = JPH::Mat44::sIdentity();
        JPH::AABox boundsA;
        JPH::AABox boundsB;
        {
            const JPH::BodyLockRead lockA(lockInterface, idA);
            if (!lockA.Succeeded()) {
                return false;
            }
            const JPH::Body& bodyA = lockA.GetBody();
            shapeA = bodyA.GetShape();
            if (shapeA == nullptr) {
                return false;
            }
            transformA = bodyA.GetCenterOfMassTransform().ToMat44();
            boundsA = bodyA.GetWorldSpaceBounds();
        }
        {
            const JPH::BodyLockRead lockB(lockInterface, idB);
            if (!lockB.Succeeded()) {
                return false;
            }
            const JPH::Body& bodyB = lockB.GetBody();
            shapeB = bodyB.GetShape();
            if (shapeB == nullptr) {
                return false;
            }
            transformB = bodyB.GetCenterOfMassTransform().ToMat44();
            boundsB = bodyB.GetWorldSpaceBounds();
        }
        if (shapeA->GetSubType() == JPH::EShapeSubType::Empty ||
            shapeB->GetSubType() == JPH::EShapeSubType::Empty) {
            return false;
        }
        if (!boundsA.Overlaps(boundsB)) {
            return false;
        }
        if (shapeA->GetSubType() == JPH::EShapeSubType::Plane &&
            shapeB->GetSubType() != JPH::EShapeSubType::Plane) {
            std::swap(shapeA, shapeB);
            std::swap(transformA, transformB);
        }
        if (shapeA->GetSubType() == JPH::EShapeSubType::Plane &&
            shapeB->GetSubType() == JPH::EShapeSubType::Plane) {
            return false;
        }
        JPH::CollideShapeSettings collideSettings;
        JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> collector;
        JPH::CollisionDispatch::sCollideShapeVsShape(
            shapeA.GetPtr(), shapeB.GetPtr(), JPH::Vec3::sReplicate(1.0f),
            JPH::Vec3::sReplicate(1.0f), transformA, transformB, JPH::SubShapeIDCreator(),
            JPH::SubShapeIDCreator(), collideSettings, collector);
        return collector.HadHit();
    }

    // 休眠期间被挂起的接触：若移动/改形状后已不再重叠，补发 Exit 并移除。
    void ValidateSuspendedContactsForBody(const JPH::BodyID& movedId) {
        if (movedId.IsInvalid() || activeContacts.empty()) {
            return;
        }
        std::vector<JPH::SubShapeIDPair> stale;
        for (const auto& [pair, record] : activeContacts) {
            if (!record.sleepSuspended) {
                continue;
            }
            if (pair.GetBody1ID() != movedId && pair.GetBody2ID() != movedId) {
                continue;
            }
            if (!BodiesOverlap(pair.GetBody1ID(), pair.GetBody2ID())) {
                stale.push_back(pair);
            }
        }
        for (const JPH::SubShapeIDPair& pair : stale) {
            const auto it = activeContacts.find(pair);
            if (it != activeContacts.end()) {
                EmitExit(it->second);
                activeContacts.erase(it);
            }
        }
    }

    void EmitExit(const ContactRecord& record) {
        PhysicsEvent3D event;
        event.kind = PhysicsEvent3D::Kind::End;
        event.bodyA = record.bodyA;
        event.bodyB = record.bodyB;
        event.isTrigger = record.isTrigger;
        pendingEvents.push_back(event);
    }

    void HandleContactAdded(const JPH::Body& body1, const JPH::Body& body2,
                            const JPH::ContactManifold& manifold,
                            JPH::ContactSettings& contactSettings) {
        const BodyHandle handleA = UnpackHandle(body1.GetUserData());
        const BodyHandle handleB = UnpackHandle(body2.GetUserData());
        const JPH::SubShapeIDPair key(body1.GetID(), manifold.mSubShapeID1, body2.GetID(),
                                      manifold.mSubShapeID2);
        const bool isTrigger = body1.IsSensor() || body2.IsSensor() || contactSettings.mIsSensor;
        const auto [it, inserted] =
            activeContacts.emplace(key, ContactRecord{handleA, handleB, isTrigger});
        if (!inserted) {
            it->second.sleepSuspended = false; // 休眠唤醒后的重复 Added：恢复活动接触，不重发 Begin
            return;
        }

        PhysicsEvent3D event;
        event.kind = PhysicsEvent3D::Kind::Begin;
        event.bodyA = handleA;
        event.bodyB = handleB;
        event.isTrigger = isTrigger;
        if (manifold.mRelativeContactPointsOn1.size() > 0) {
            event.point = ToGlmVec3(manifold.GetWorldSpaceContactPointOn1(0));
        } else {
            event.point = ToGlmVec3(manifold.mBaseOffset);
        }
        event.normal = ToGlmVec3(manifold.mWorldSpaceNormal);
        if (!isTrigger) {
            JPH::CollisionEstimationResult estimate;
            JPH::EstimateCollisionResponse(body1, body2, manifold, estimate, contactSettings);
            float impulse = 0.0f;
            for (JPH::uint i = 0; i < estimate.mContactImpulse.size(); ++i) {
                impulse += std::fabs(estimate.mContactImpulse[i]);
            }
            event.impulse = impulse;
        }
        pendingEvents.push_back(event);
    }

    void HandleContactRemoved(const JPH::SubShapeIDPair& pair) {
        const auto it = activeContacts.find(pair);
        if (it == activeContacts.end()) {
            return;
        }
        // Jolt 在物体休眠时也会回调 OnContactRemoved（回调内 IsActive()==false）。
        // 静态体 IsActive() 恒为 false，必须先排除静态体，只把非静态且非活动当作休眠。
        const JPH::BodyLockInterfaceNoLock& lockInterface =
            physicsSystem->GetBodyLockInterfaceNoLock();
        const JPH::Body* body1 = lockInterface.TryGetBody(pair.GetBody1ID());
        const JPH::Body* body2 = lockInterface.TryGetBody(pair.GetBody2ID());
        const bool body1Sleeping = body1 != nullptr && !body1->IsStatic() && !body1->IsActive();
        const bool body2Sleeping = body2 != nullptr && !body2->IsStatic() && !body2->IsActive();
        if (body1Sleeping || body2Sleeping) {
            it->second.sleepSuspended = true;
            return; // 保留接触记录，唤醒后不重复 Begin、真正分离时再补 Exit
        }
        EmitExit(it->second);
        activeContacts.erase(it);
    }
};

void JoltWorld3D::Impl::Listener::OnContactAdded(const JPH::Body& body1, const JPH::Body& body2,
                                                 const JPH::ContactManifold& manifold,
                                                 JPH::ContactSettings& settings) {
    owner->HandleContactAdded(body1, body2, manifold, settings);
}

void JoltWorld3D::Impl::Listener::OnContactRemoved(const JPH::SubShapeIDPair& pair) {
    owner->HandleContactRemoved(pair);
}

JoltWorld3D::JoltWorld3D() : JoltWorld3D(PhysicsSettings3D{}) {}

JoltWorld3D::JoltWorld3D(const PhysicsSettings3D& settings) {
    AcquireJoltGlobal();
    g_JoltWorldCount.fetch_add(1, std::memory_order_relaxed);
    m_Impl = std::make_unique<Impl>(settings);
    GS_LOG_INFO("JoltWorld3D: 初始化完成（gravity=({:.2f}, {:.2f}, {:.2f}) m/s^2，"
                "fixedDt={:.5f}s，maxSubSteps={}，容量 bodies={}/pairs={}/contacts={}）",
                settings.gravity.x, settings.gravity.y, settings.gravity.z, settings.fixedDt,
                settings.maxSubSteps, settings.maxBodies, settings.maxBodyPairs,
                settings.maxContactConstraints);
}

JoltWorld3D::~JoltWorld3D() {
    m_Impl.reset();
    const int remaining =
        g_JoltWorldCount.fetch_sub(1, std::memory_order_relaxed) - 1;
    ReleaseJoltGlobal();
    if (remaining == 0) {
        int refCount = 0;
        {
            std::lock_guard<std::mutex> lock(g_JoltGlobalMutex);
            refCount = g_JoltGlobalRefCount;
        }
        const long long expected = refCount > 0 ? g_JoltGlobalBaselineBytes : 0;
        const long long live = g_JoltLiveBytes.load(std::memory_order_relaxed);
        const unsigned long long allocs = g_JoltAllocCount.load(std::memory_order_relaxed);
        const unsigned long long frees = g_JoltFreeCount.load(std::memory_order_relaxed);
        if (live == expected) {
            GS_LOG_INFO("JoltWorld3D: 内存释放检查通过（世界残留=0 bytes，live={} expected={}，"
                        "累计 allocs={} frees={}，globalRefs={}）",
                        live, expected, allocs, frees, refCount);
        } else {
            GS_LOG_WARN("JoltWorld3D: 内存释放检查失败（世界残留={} bytes，live={} "
                        "expected={}，累计 allocs={} frees={}，globalRefs={}）",
                        live - expected, live, expected, allocs, frees, refCount);
        }
    }
}

BodyHandle JoltWorld3D::CreateBody(const BodyDesc3D& desc) {
    if (m_Impl == nullptr) {
        return BodyHandle{};
    }
    if (!FiniteVec3(desc.position) || !FiniteVec3(desc.linearVelocity) ||
        !FiniteVec3(desc.angularVelocity) || !FiniteQuat(desc.rotation) ||
        !std::isfinite(desc.gravityScale) || !std::isfinite(desc.linearDamping) ||
        !std::isfinite(desc.angularDamping) || desc.linearDamping < 0.0f ||
        desc.angularDamping < 0.0f) {
        GS_LOG_WARN("JoltWorld3D: CreateBody 参数非法（含非有限值或负阻尼），拒绝创建");
        return BodyHandle{};
    }
    glm::quat rotation;
    if (!NormalizeQuat(desc.rotation, rotation)) {
        GS_LOG_WARN("JoltWorld3D: CreateBody 旋转四元数非法或为零，拒绝创建");
        return BodyHandle{};
    }

    Impl::BodyRecord record;
    record.type = desc.type;
    const BodyHandle handle = m_Impl->bodies.Create(record);

    JPH::BodyCreationSettings settings(
        m_Impl->emptyShape.GetPtr(), ToJoltRVec3(desc.position), ToJoltQuat(rotation),
        ToJoltMotionType(desc.type), 0);
    settings.mLinearVelocity = ToJoltVec3(desc.linearVelocity);
    settings.mAngularVelocity = ToJoltVec3(desc.angularVelocity);
    // Jolt 默认阻尼 0.05，这里必须用引擎侧显式值覆盖（默认 0 = 无阻尼）。
    settings.mLinearDamping = desc.linearDamping;
    settings.mAngularDamping = desc.angularDamping;
    settings.mGravityFactor = desc.gravityScale;
    settings.mAllowSleeping = desc.allowSleep;
    settings.mFriction = m_Impl->settings.defaultFriction;
    settings.mRestitution = m_Impl->settings.defaultRestitution;
    settings.mCollisionGroup =
        JPH::CollisionGroup(m_Impl->groupFilter.GetPtr(), 0xFFFFFFFFu, 0xFFFFFFFFu);
    settings.mUserData = PackHandle(handle);
    // EmptyShape 质量为 0，Jolt 拒绝动态/运动学零质量：建体给一个合法占位质量，
    // 后续 AddShape 用 SetShape(updateMassProperties=true) 换成真实形状质量。
    settings.mOverrideMassProperties =
        JPH::EOverrideMassProperties::MassAndInertiaProvided;
    settings.mMassPropertiesOverride.mMass = 1.0f;
    settings.mMassPropertiesOverride.mInertia = JPH::Mat44::sIdentity();

    const JPH::EActivation activation =
        desc.type == BodyType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
    const JPH::BodyID id =
        m_Impl->physicsSystem->GetBodyInterface().CreateAndAddBody(settings, activation);
    if (id.IsInvalid()) {
        m_Impl->bodies.Destroy(handle);
        GS_LOG_WARN("JoltWorld3D: CreateAndAddBody 失败（刚体容量耗尽？），已回收句柄");
        return BodyHandle{};
    }
    if (Impl::BodyRecord* stored = m_Impl->bodies.Get(handle); stored != nullptr) {
        stored->id = id;
    }
    return handle;
}

void JoltWorld3D::DestroyBody(BodyHandle body) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: DestroyBody 收到无效刚体句柄");
        return;
    }
    const JPH::BodyID bodyId = record->id;

    // 先为仍处于活动状态的接触补发 Exit（destroy 后 Jolt 不再为它回调 OnContactRemoved）。
    for (auto it = m_Impl->activeContacts.begin(); it != m_Impl->activeContacts.end();) {
        const JPH::SubShapeIDPair& pair = it->first;
        if (pair.GetBody1ID() == bodyId || pair.GetBody2ID() == bodyId) {
            m_Impl->EmitExit(it->second);
            it = m_Impl->activeContacts.erase(it);
        } else {
            ++it;
        }
    }

    // SlotMap 不提供按键回收句柄；通过记录中的 activeShape 回收唯一活动形状，
    // 并兜底清掉可能残留的槽（M9.3 每刚体仅一个形状）。
    if (!record->activeShape.IsNull()) {
        m_Impl->shapes.Destroy(record->activeShape);
    }

    if (m_Impl->physicsSystem != nullptr && !bodyId.IsInvalid()) {
        JPH::BodyInterface& bodyInterface = m_Impl->physicsSystem->GetBodyInterface();
        bodyInterface.RemoveBody(bodyId);
        bodyInterface.DestroyBody(bodyId);
    }
    m_Impl->bodies.Destroy(body);
}

ShapeId JoltWorld3D::AddShape(BodyHandle body, const ShapeDesc3D& shape) {
    if (m_Impl == nullptr) {
        return ShapeId{};
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: AddShape 收到无效刚体句柄");
        return ShapeId{};
    }
    if (!record->activeShape.IsNull() && m_Impl->shapes.Valid(record->activeShape)) {
        GS_LOG_WARN("JoltWorld3D: M9 每刚体仅支持一个活动形状，拒绝追加第二个形状");
        return ShapeId{};
    }
    if (!ValidateShapeDesc3D(shape)) {
        GS_LOG_WARN("JoltWorld3D: AddShape 形状 '{}' 几何/材质参数非法，拒绝添加",
                    ShapeTypeName(shape.type));
        return ShapeId{};
    }
    if (!IsShapeCompatibleWithBody(shape.type, record->type)) {
        const char* reason =
            shape.type == ShapeType3D::Plane
                ? "plane 仅支持静态刚体"
                : (shape.type == ShapeType3D::ConcaveMesh
                       ? "concave_mesh 仅支持静态刚体"
                       : "mesh 仅支持静态/运动学刚体（不支持动态刚体）");
        GS_LOG_WARN("JoltWorld3D: AddShape 形状 '{}' 与刚体类型不兼容（{}），拒绝添加",
                    ShapeTypeName(shape.type), reason);
        return ShapeId{};
    }

    const JPH::ShapeRefC finalShape = m_Impl->BuildShape(shape, "AddShape");
    if (!finalShape) {
        GS_LOG_WARN("JoltWorld3D: AddShape 形状 '{}' 构建失败，拒绝添加",
                    ShapeTypeName(shape.type));
        return ShapeId{};
    }

    Impl::ShapeRecord shapeRecord;
    shapeRecord.body = body;
    shapeRecord.shape = finalShape;
    const ShapeId shapeId = m_Impl->shapes.Create(std::move(shapeRecord));

    JPH::BodyInterface& bodyInterface = m_Impl->physicsSystem->GetBodyInterface();
    bodyInterface.SetShape(record->id, finalShape.GetPtr(), /*inUpdateMassProperties=*/true,
                           JPH::EActivation::Activate);
    bodyInterface.SetFriction(record->id, shape.friction);
    bodyInterface.SetRestitution(record->id, shape.restitution);
    bodyInterface.SetIsSensor(record->id, shape.isTrigger);
    bodyInterface.SetCollisionGroup(
        record->id,
        JPH::CollisionGroup(m_Impl->groupFilter.GetPtr(), shape.filter.layer, shape.filter.mask));
    record->activeShape = shapeId;
    record->isTrigger = shape.isTrigger;
    m_Impl->WakeContactPartners(record->id);
    m_Impl->ValidateSuspendedContactsForBody(record->id);
    return shapeId;
}

void JoltWorld3D::RemoveShape(BodyHandle body, ShapeId shape) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: RemoveShape 收到无效刚体句柄");
        return;
    }
    Impl::ShapeRecord* shapeRecord = m_Impl->shapes.Get(shape);
    if (shapeRecord == nullptr || shapeRecord->body != body) {
        GS_LOG_WARN("JoltWorld3D: RemoveShape 收到无效或不属于该刚体的形状句柄");
        return;
    }

    JPH::BodyInterface& bodyInterface = m_Impl->physicsSystem->GetBodyInterface();
    // 用空形状替换；保留现有质量（不再重算），避免 EmptyShape 零质量触发断言。
    bodyInterface.SetShape(record->id, m_Impl->emptyShape.GetPtr(),
                           /*inUpdateMassProperties=*/false, JPH::EActivation::Activate);
    bodyInterface.SetFriction(record->id, m_Impl->settings.defaultFriction);
    bodyInterface.SetRestitution(record->id, m_Impl->settings.defaultRestitution);
    bodyInterface.SetIsSensor(record->id, false);
    bodyInterface.SetCollisionGroup(
        record->id,
        JPH::CollisionGroup(m_Impl->groupFilter.GetPtr(), 0xFFFFFFFFu, 0xFFFFFFFFu));
    record->activeShape = ShapeId{};
    record->isTrigger = false;
    m_Impl->shapes.Destroy(shape);
    m_Impl->WakeContactPartners(record->id);
    m_Impl->ValidateSuspendedContactsForBody(record->id);
}

void JoltWorld3D::SetTransform(BodyHandle body, const glm::vec3& position,
                               const glm::quat& rotation) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: SetTransform 收到无效刚体句柄");
        return;
    }
    glm::quat normalized;
    if (!FiniteVec3(position) || !NormalizeQuat(rotation, normalized)) {
        GS_LOG_WARN("JoltWorld3D: SetTransform 参数非法（含非有限值或非法四元数），已忽略");
        return;
    }
    record->hasKinematicTarget = false;
    const bool sensor = record->isTrigger;
    JPH::AABox oldBounds;
    bool hasOldBounds = false;
    if (sensor && !record->id.IsInvalid()) {
        const JPH::BodyLockRead lock(m_Impl->physicsSystem->GetBodyLockInterface(), record->id);
        if (lock.Succeeded()) {
            oldBounds = lock.GetBody().GetWorldSpaceBounds();
            hasOldBounds = true;
        }
    }
    m_Impl->physicsSystem->GetBodyInterface().SetPositionAndRotation(
        record->id, ToJoltRVec3(position), ToJoltQuat(normalized), JPH::EActivation::Activate);
    if (sensor && hasOldBounds) {
        JPH::AABox newBounds;
        bool hasNewBounds = false;
        {
            const JPH::BodyLockRead lock(m_Impl->physicsSystem->GetBodyLockInterface(),
                                         record->id);
            if (lock.Succeeded()) {
                newBounds = lock.GetBody().GetWorldSpaceBounds();
                hasNewBounds = true;
            }
        }
        const JPH::Vec3 margin = JPH::Vec3::sReplicate(0.05f);
        oldBounds.ExpandBy(margin);
        m_Impl->WakeSleepingBodiesInBounds(oldBounds);
        if (hasNewBounds) {
            newBounds.ExpandBy(margin);
            m_Impl->WakeSleepingBodiesInBounds(newBounds);
        }
    }
    m_Impl->ValidateSuspendedContactsForBody(record->id);
}

BodyState3D JoltWorld3D::GetState(BodyHandle body) const {
    BodyState3D state;
    if (m_Impl == nullptr) {
        return state;
    }
    const Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr || record->id.IsInvalid()) {
        return state;
    }
    const JPH::BodyLockRead lock(m_Impl->physicsSystem->GetBodyLockInterface(), record->id);
    if (!lock.Succeeded()) {
        return state;
    }
    const JPH::Body& joltBody = lock.GetBody();
    state.position = ToGlmVec3(joltBody.GetPosition());
    state.rotation = glm::normalize(ToGlmQuat(joltBody.GetRotation()));
    state.linearVelocity = ToGlmVec3(joltBody.GetLinearVelocity());
    state.angularVelocity = ToGlmVec3(joltBody.GetAngularVelocity());
    return state;
}

void JoltWorld3D::SetLinearVelocity(BodyHandle body, const glm::vec3& velocity) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: SetLinearVelocity 收到无效刚体句柄");
        return;
    }
    if (!FiniteVec3(velocity)) {
        GS_LOG_WARN("JoltWorld3D: SetLinearVelocity 含非有限值，已忽略");
        return;
    }
    m_Impl->physicsSystem->GetBodyInterface().SetLinearVelocity(record->id,
                                                                 ToJoltVec3(velocity));
}

void JoltWorld3D::SetAngularVelocity(BodyHandle body, const glm::vec3& radiansPerSecond) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: SetAngularVelocity 收到无效刚体句柄");
        return;
    }
    if (!FiniteVec3(radiansPerSecond)) {
        GS_LOG_WARN("JoltWorld3D: SetAngularVelocity 含非有限值，已忽略");
        return;
    }
    m_Impl->physicsSystem->GetBodyInterface().SetAngularVelocity(
        record->id, ToJoltVec3(radiansPerSecond));
}

void JoltWorld3D::AddForce(BodyHandle body, const glm::vec3& force) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: AddForce 收到无效刚体句柄");
        return;
    }
    if (!FiniteVec3(force)) {
        GS_LOG_WARN("JoltWorld3D: AddForce 含非有限值，已忽略");
        return;
    }
    m_Impl->physicsSystem->GetBodyInterface().AddForce(record->id, ToJoltVec3(force),
                                                       JPH::EActivation::Activate);
}

void JoltWorld3D::AddForceAtPoint(BodyHandle body, const glm::vec3& force,
                                  const glm::vec3& worldPoint) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: AddForceAtPoint 收到无效刚体句柄");
        return;
    }
    if (!FiniteVec3(force) || !FiniteVec3(worldPoint)) {
        GS_LOG_WARN("JoltWorld3D: AddForceAtPoint 含非有限值，已忽略");
        return;
    }
    m_Impl->physicsSystem->GetBodyInterface().AddForce(
        record->id, ToJoltVec3(force), ToJoltRVec3(worldPoint), JPH::EActivation::Activate);
}

void JoltWorld3D::AddImpulse(BodyHandle body, const glm::vec3& impulse) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: AddImpulse 收到无效刚体句柄");
        return;
    }
    if (!FiniteVec3(impulse)) {
        GS_LOG_WARN("JoltWorld3D: AddImpulse 含非有限值，已忽略");
        return;
    }
    m_Impl->physicsSystem->GetBodyInterface().AddImpulse(record->id, ToJoltVec3(impulse));
}

void JoltWorld3D::SetKinematicTarget(BodyHandle body, const glm::vec3& position,
                                     const glm::quat& rotation) {
    if (m_Impl == nullptr) {
        return;
    }
    Impl::BodyRecord* record = m_Impl->bodies.Get(body);
    if (record == nullptr) {
        GS_LOG_WARN("JoltWorld3D: SetKinematicTarget 收到无效刚体句柄");
        return;
    }
    if (record->type != BodyType::Kinematic) {
        GS_LOG_WARN("JoltWorld3D: SetKinematicTarget 仅适用于 kinematic 刚体，已忽略");
        return;
    }
    glm::quat normalized;
    if (!FiniteVec3(position) || !NormalizeQuat(rotation, normalized)) {
        GS_LOG_WARN("JoltWorld3D: SetKinematicTarget 参数非法，已忽略");
        return;
    }
    record->hasKinematicTarget = true;
    record->kinematicPosition = position;
    record->kinematicRotation = normalized;
}

void JoltWorld3D::SetGravity(const glm::vec3& gravity) {
    if (m_Impl == nullptr || m_Impl->physicsSystem == nullptr) {
        return;
    }
    if (!FiniteVec3(gravity)) {
        GS_LOG_WARN("JoltWorld3D: SetGravity 含非有限值，已忽略");
        return;
    }
    m_Impl->physicsSystem->SetGravity(ToJoltVec3(gravity));
}

void JoltWorld3D::Step(float fixedDeltaSeconds) {
    if (m_Impl == nullptr || m_Impl->physicsSystem == nullptr ||
        !std::isfinite(fixedDeltaSeconds) || !(fixedDeltaSeconds > 0.0f)) {
        return;
    }
    JPH::BodyInterface& bodyInterface = m_Impl->physicsSystem->GetBodyInterface();
    // 运动学目标用 MoveKinematic 在 Update 前换算成本步速度；目标保持到下次修改，
    // 这样一帧内多个固定子步也能继续朝目标推进。
    m_Impl->bodies.ForEach([&](Impl::BodyRecord& record) {
        if (record.hasKinematicTarget && !record.id.IsInvalid()) {
            bodyInterface.MoveKinematic(record.id, ToJoltRVec3(record.kinematicPosition),
                                        ToJoltQuat(record.kinematicRotation),
                                        fixedDeltaSeconds);
        }
    });
    const JPH::EPhysicsUpdateError error = m_Impl->physicsSystem->Update(
        fixedDeltaSeconds, 1, m_Impl->tempAllocator.get(), m_Impl->jobSystem.get());
    if (error != JPH::EPhysicsUpdateError::None) {
        GS_LOG_WARN("JoltWorld3D: PhysicsSystem::Update 返回错误码 {}（0x{:X}）",
                    static_cast<int>(error), static_cast<unsigned>(error));
    }
}

void JoltWorld3D::DrainEvents(std::vector<PhysicsEvent3D>& out) {
    if (m_Impl == nullptr) {
        return;
    }
    out.insert(out.end(), m_Impl->pendingEvents.begin(), m_Impl->pendingEvents.end());
    m_Impl->pendingEvents.clear();
}

bool JoltWorld3D::Raycast(const Ray3D& ray, float maxDistance, u32 layerMask, HitInfo3D& out) {
    if (m_Impl == nullptr || m_Impl->physicsSystem == nullptr) {
        return false;
    }
    if (!FiniteVec3(ray.origin) || !FiniteVec3(ray.direction) ||
        !std::isfinite(maxDistance) || !(maxDistance > 0.0f)) {
        return false;
    }
    const float directionLengthSquared = glm::dot(ray.direction, ray.direction);
    if (!std::isfinite(directionLengthSquared) || !(directionLengthSquared > 1.0e-6f)) {
        return false;
    }
    const glm::vec3 direction = glm::normalize(ray.direction);
    const JPH::RRayCast joltRay(ToJoltRVec3(ray.origin), ToJoltVec3(direction * maxDistance));
    JPH::RayCastResult hit;
    const QueryLayerMaskBodyFilter bodyFilter(layerMask, BodyHandle{});
    if (!m_Impl->physicsSystem->GetNarrowPhaseQuery().CastRay(joltRay, hit, {}, {}, bodyFilter)) {
        return false;
    }
    const JPH::BodyLockRead lock(m_Impl->physicsSystem->GetBodyLockInterface(), hit.mBodyID);
    if (!lock.Succeeded()) {
        return false;
    }
    const JPH::Body& body = lock.GetBody();
    const BodyHandle handle = UnpackHandle(body.GetUserData());
    Impl::BodyRecord* record = m_Impl->bodies.Get(handle);
    if (record == nullptr || record->id != hit.mBodyID) {
        return false;
    }
    const JPH::RVec3 point = joltRay.GetPointOnRay(hit.mFraction);
    out.body = handle;
    out.shape = record->activeShape;
    out.point = ToGlmVec3(point);
    out.normal = ToGlmVec3(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point));
    out.fraction = hit.mFraction;
    out.distance = hit.mFraction * maxDistance;
    return true;
}

usize JoltWorld3D::Overlap(const ShapeDesc3D& shape, const glm::vec3& position,
                           const glm::quat& rotation, u32 layerMask, HitInfo3D* out,
                           usize capacity) {
    if (m_Impl == nullptr || m_Impl->physicsSystem == nullptr || out == nullptr ||
        capacity == 0 || !FiniteVec3(position)) {
        return 0;
    }
    glm::quat normalized;
    if (!NormalizeQuat(rotation, normalized)) {
        return 0;
    }
    if (shape.type == ShapeType3D::Plane) {
        GS_LOG_WARN("JoltWorld3D: Overlap 不支持 Plane 作为查询形状");
        return 0;
    }
    if (!ValidateShapeDesc3D(shape)) {
        GS_LOG_WARN("JoltWorld3D: Overlap 查询形状 '{}' 参数非法，已拒绝",
                    ShapeTypeName(shape.type));
        return 0;
    }
    const JPH::ShapeRefC queryShape = m_Impl->BuildShape(shape, "Overlap");
    if (!queryShape) {
        return 0;
    }

    const JPH::RMat44 worldTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(normalized), ToJoltRVec3(position));
    const JPH::RMat44 comTransform = worldTransform.PreTranslated(queryShape->GetCenterOfMass());
    const JPH::RVec3 baseOffset = ToJoltRVec3(position);
    JPH::CollideShapeSettings collideSettings;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    const QueryLayerMaskBodyFilter bodyFilter(layerMask, BodyHandle{});
    m_Impl->physicsSystem->GetNarrowPhaseQuery().CollideShape(
        queryShape.GetPtr(), JPH::Vec3::sReplicate(1.0f), comTransform, collideSettings,
        baseOffset, collector, {}, {}, bodyFilter);
    collector.Sort();

    const glm::vec3 queryCenter = position + normalized * shape.offset;
    usize count = 0;
    for (const JPH::CollideShapeResult& hit : collector.mHits) {
        if (count >= capacity) {
            break;
        }
        const JPH::BodyLockRead lock(m_Impl->physicsSystem->GetBodyLockInterface(),
                                     hit.mBodyID2);
        if (!lock.Succeeded()) {
            continue;
        }
        const JPH::Body& body = lock.GetBody();
        const BodyHandle handle = UnpackHandle(body.GetUserData());
        Impl::BodyRecord* record = m_Impl->bodies.Get(handle);
        if (record == nullptr || record->id != hit.mBodyID2) {
            continue;
        }
        HitInfo3D info;
        info.body = handle;
        info.shape = record->activeShape;
        info.point = ToGlmVec3(baseOffset + JPH::RVec3(hit.mContactPointOn2));
        const glm::vec3 delta = info.point - queryCenter;
        const float deltaLength = glm::length(delta);
        info.normal = deltaLength > 1.0e-4f ? delta / deltaLength : glm::vec3{0.0f};
        info.distance = 0.0f;
        info.fraction = 0.0f;
        out[count++] = info;
    }
    return count;
}

bool JoltWorld3D::ShapeCast(const ShapeDesc3D& shape, const glm::vec3& position,
                            const glm::quat& rotation, const glm::vec3& displacement,
                            u32 layerMask, HitInfo3D& out, BodyHandle ignoreBody) {
    if (m_Impl == nullptr || m_Impl->physicsSystem == nullptr) {
        return false;
    }
    if (!FiniteVec3(position) || !FiniteVec3(displacement)) {
        return false;
    }
    glm::quat normalized;
    if (!NormalizeQuat(rotation, normalized)) {
        return false;
    }
    const float displacementLength = glm::length(displacement);
    if (!std::isfinite(displacementLength) || !(displacementLength > 1.0e-6f)) {
        return false;
    }
    if (shape.type == ShapeType3D::Plane) {
        GS_LOG_WARN("JoltWorld3D: ShapeCast 不支持 Plane 作为查询形状");
        return false;
    }
    if (!ValidateShapeDesc3D(shape)) {
        GS_LOG_WARN("JoltWorld3D: ShapeCast 查询形状 '{}' 参数非法，已拒绝",
                    ShapeTypeName(shape.type));
        return false;
    }
    const JPH::ShapeRefC queryShape = m_Impl->BuildShape(shape, "ShapeCast");
    if (!queryShape) {
        return false;
    }

    const JPH::RMat44 worldTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(normalized), ToJoltRVec3(position));
    const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(
        queryShape.GetPtr(), JPH::Vec3::sReplicate(1.0f), worldTransform,
        ToJoltVec3(displacement));
    const JPH::RVec3 baseOffset = ToJoltRVec3(position);
    JPH::ShapeCastSettings castSettings;
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    const QueryLayerMaskBodyFilter bodyFilter(layerMask, ignoreBody);
    m_Impl->physicsSystem->GetNarrowPhaseQuery().CastShape(cast, castSettings, baseOffset,
                                                           collector, {}, {}, bodyFilter);
    if (!collector.HadHit()) {
        return false;
    }
    const JPH::ShapeCastResult& hit = collector.mHit;
    const JPH::BodyLockRead lock(m_Impl->physicsSystem->GetBodyLockInterface(), hit.mBodyID2);
    if (!lock.Succeeded()) {
        return false;
    }
    const JPH::Body& body = lock.GetBody();
    const BodyHandle handle = UnpackHandle(body.GetUserData());
    Impl::BodyRecord* record = m_Impl->bodies.Get(handle);
    if (record == nullptr || record->id != hit.mBodyID2) {
        return false;
    }
    out.body = handle;
    out.shape = record->activeShape;
    out.fraction = std::clamp(hit.mFraction, 0.0f, 1.0f);
    out.distance = out.fraction * displacementLength;
    out.point = ToGlmVec3(baseOffset + JPH::RVec3(hit.mContactPointOn2));
    out.normal = ToGlmVec3(-hit.mPenetrationAxis.NormalizedOr(JPH::Vec3::sZero()));
    return true;
}

// ---- M9.6 JoltCharacterBridge ------------------------------------------------

std::unique_ptr<ICharacterBridge3D> JoltWorld3D::CreateCharacterBridge3D() {
    if (m_Impl == nullptr) {
        return nullptr;
    }
    return std::make_unique<JoltCharacterBridge>(*this);
}

struct JoltCharacterBridge::Impl {
    struct Record {
        CharacterHandle3D handle{};
        BodyHandle eventBody{};
        JPH::Character* character = nullptr;
        JPH::ShapeRefC shape;
        float radius = 0.0f;
        float height = 0.0f;
        float halfHeight = 0.0f;
        float cosSlopeLimit = 0.0f;
        u32 layer = 0xFFFFFFFFu;
        u32 mask = 0xFFFFFFFFu;
        bool added = false;
        MoveResult3D lastResult;
    };

    JoltWorld3D* world = nullptr;
    SlotMap<Record> characters;
};

JoltCharacterBridge::JoltCharacterBridge(JoltWorld3D& world)
    : m_Impl(std::make_unique<Impl>()) {
    m_Impl->world = &world;
}

JoltCharacterBridge::~JoltCharacterBridge() {
    if (m_Impl == nullptr) {
        return;
    }
    std::vector<CharacterHandle3D> handles;
    m_Impl->characters.ForEach(
        [&handles](Impl::Record& record) { handles.push_back(record.handle); });
    for (const CharacterHandle3D handle : handles) {
        DestroyCharacter(handle);
    }
    m_Impl.reset();
}

CharacterHandle3D JoltCharacterBridge::CreateCharacter(const CharacterDesc3D& desc) {
    if (m_Impl == nullptr || m_Impl->world == nullptr || m_Impl->world->m_Impl == nullptr) {
        return CharacterHandle3D{};
    }
    if (!FiniteVec3(desc.position) || !FiniteVec3(desc.linearVelocity) ||
        !FiniteQuat(desc.rotation) || !std::isfinite(desc.radius) ||
        !std::isfinite(desc.height) || !(desc.radius > 0.0f) || !(desc.height > 0.0f) ||
        !(desc.height >= 2.0f * desc.radius) ||
        !std::isfinite(desc.slopeLimitDegrees) || desc.slopeLimitDegrees < 0.0f ||
        !(desc.slopeLimitDegrees < 90.0f) || !std::isfinite(desc.mass) ||
        !(desc.mass > 0.0f) || !std::isfinite(desc.friction) || desc.friction < 0.0f) {
        GS_LOG_WARN("JoltCharacterBridge: CreateCharacter 参数非法，已拒绝");
        return CharacterHandle3D{};
    }
    glm::quat rotation;
    if (!NormalizeQuat(desc.rotation, rotation)) {
        GS_LOG_WARN("JoltCharacterBridge: CreateCharacter 旋转四元数非法或为零，已拒绝");
        return CharacterHandle3D{};
    }

    JoltWorld3D::Impl& world = *m_Impl->world->m_Impl;
    if (world.physicsSystem == nullptr) {
        return CharacterHandle3D{};
    }

    const float halfSegment = std::max(desc.height * 0.5f - desc.radius, 0.0f);
    const float halfHeight = halfSegment + desc.radius;

    JPH::CapsuleShapeSettings capsuleSettings(halfSegment, desc.radius);
    capsuleSettings.mDensity = 1.0f;
    const JPH::CapsuleShapeSettings::ShapeResult capsuleResult = capsuleSettings.Create();
    if (capsuleResult.HasError()) {
        GS_LOG_WARN("JoltCharacterBridge: 胶囊形状创建失败：{}",
                    capsuleResult.GetError().c_str());
        return CharacterHandle3D{};
    }
    JPH::ShapeRefC capsule(capsuleResult.Get());
    // 胶囊底端放在局部原点（脚底）；引擎 Transform 位于胶囊几何中心，
    // 二者换算固定为 center = foot + rotation * (0, halfHeight, 0)。
    JPH::ShapeRefC shape(new JPH::RotatedTranslatedShape(
        JPH::Vec3(0.0f, halfHeight, 0.0f), JPH::Quat::sIdentity(), capsule.GetPtr()));

    Impl::Record initial;
    initial.radius = desc.radius;
    initial.height = desc.height;
    initial.halfHeight = halfHeight;
    initial.cosSlopeLimit = std::cos(desc.slopeLimitDegrees * 3.14159265358979323846f / 180.0f);
    initial.layer = desc.layer;
    initial.mask = desc.mask;
    initial.shape = shape;
    const CharacterHandle3D handle = m_Impl->characters.Create(initial);
    if ((handle.index & 0x80000000u) != 0u) {
        m_Impl->characters.Destroy(handle);
        GS_LOG_WARN("JoltCharacterBridge: 角色句柄槽位溢出（无法分配事件命名空间），拒绝创建");
        return CharacterHandle3D{};
    }
    Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr) {
        return CharacterHandle3D{};
    }
    record->handle = handle;
    record->eventBody = BodyHandle{handle.index | 0x80000000u, handle.generation};

    JPH::CharacterSettings settings;
    settings.mUp = JPH::Vec3::sAxisY();
    settings.mMaxSlopeAngle =
        JPH::DegreesToRadians(std::clamp(desc.slopeLimitDegrees, 0.01f, 89.9f));
    settings.mShape = shape;
    settings.mLayer = 0;
    settings.mMass = desc.mass;
    settings.mFriction = desc.friction;
    // 重力由 PhysicsSystem3D 在每个固定步内自行积分（坡面静止不滑、30/60 轨迹一致）。
    settings.mGravityFactor = 0.0f;
    settings.mEnhancedInternalEdgeRemoval = desc.enhancedSticking;

    const glm::vec3 footPosition = desc.position - rotation * glm::vec3{0.0f, halfHeight, 0.0f};
    auto* character = new JPH::Character(&settings, ToJoltRVec3(footPosition), ToJoltQuat(rotation),
                                         PackHandle(record->eventBody), world.physicsSystem.get());
    if (character->GetBodyID().IsInvalid()) {
        delete character;
        m_Impl->characters.Destroy(handle);
        GS_LOG_WARN("JoltCharacterBridge: 角色刚体创建失败（容量耗尽？），已回收角色句柄");
        return CharacterHandle3D{};
    }

    JPH::BodyInterface& bodyInterface = world.physicsSystem->GetBodyInterface();
    bodyInterface.SetCollisionGroup(
        character->GetBodyID(),
        JPH::CollisionGroup(world.groupFilter.GetPtr(), desc.layer, desc.mask));
    if (!FiniteVec3(desc.linearVelocity)) {
        character->SetLinearVelocity(JPH::Vec3::sZero());
    } else {
        character->SetLinearVelocity(ToJoltVec3(desc.linearVelocity));
    }
    character->AddToPhysicsSystem(JPH::EActivation::Activate, true);
    record->character = character;
    record->added = true;
    return handle;
}

void JoltCharacterBridge::DestroyCharacter(CharacterHandle3D handle) {
    if (m_Impl == nullptr || m_Impl->world == nullptr || m_Impl->world->m_Impl == nullptr) {
        return;
    }
    Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr) {
        return;
    }
    JoltWorld3D::Impl& world = *m_Impl->world->m_Impl;
    JPH::Character* character = record->character;
    if (character != nullptr) {
        const JPH::BodyID bodyId = character->GetBodyID();
        if (!bodyId.IsInvalid()) {
            // 与 DestroyBody 同理：销毁前为仍在活动的接触补发 Exit。
            for (auto it = world.activeContacts.begin(); it != world.activeContacts.end();) {
                const JPH::SubShapeIDPair& pair = it->first;
                if (pair.GetBody1ID() == bodyId || pair.GetBody2ID() == bodyId) {
                    world.EmitExit(it->second);
                    it = world.activeContacts.erase(it);
                } else {
                    ++it;
                }
            }
            if (record->added) {
                character->RemoveFromPhysicsSystem(true);
                record->added = false;
            }
        }
        delete character;
        record->character = nullptr;
    }
    m_Impl->characters.Destroy(handle);
}

usize JoltCharacterBridge::CharacterCount() const noexcept {
    return m_Impl != nullptr ? m_Impl->characters.Size() : 0;
}

BodyHandle JoltCharacterBridge::CharacterEventBody(CharacterHandle3D handle) const {
    if (m_Impl == nullptr) {
        return BodyHandle{};
    }
    const Impl::Record* record = m_Impl->characters.Get(handle);
    return record != nullptr ? record->eventBody : BodyHandle{};
}

void JoltCharacterBridge::SetCharacterVelocity(CharacterHandle3D handle,
                                               const glm::vec3& velocity) {
    if (m_Impl == nullptr || !FiniteVec3(velocity)) {
        return;
    }
    Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr || record->character == nullptr) {
        return;
    }
    record->character->SetLinearVelocity(ToJoltVec3(velocity), true);
}

void JoltCharacterBridge::SetCharacterTransform(CharacterHandle3D handle,
                                                const glm::vec3& center,
                                                const glm::quat& rotation) {
    if (m_Impl == nullptr || !FiniteVec3(center)) {
        return;
    }
    Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr || record->character == nullptr) {
        return;
    }
    glm::quat normalized;
    if (!NormalizeQuat(rotation, normalized)) {
        return;
    }
    const glm::vec3 foot = center - normalized * glm::vec3{0.0f, record->halfHeight, 0.0f};
    record->character->SetPositionAndRotation(ToJoltRVec3(foot), ToJoltQuat(normalized),
                                              JPH::EActivation::Activate, true);
}

bool JoltCharacterBridge::GetCharacterState(CharacterHandle3D handle, glm::vec3& outCenter,
                                            glm::quat& outRotation,
                                            glm::vec3& outVelocity) const {
    if (m_Impl == nullptr) {
        return false;
    }
    const Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr || record->character == nullptr) {
        return false;
    }
    JPH::RVec3 foot;
    JPH::Quat rotation;
    record->character->GetPositionAndRotation(foot, rotation, true);
    const glm::quat normalizedRotation = glm::normalize(ToGlmQuat(rotation));
    outCenter = ToGlmVec3(foot) + normalizedRotation * glm::vec3{0.0f, record->halfHeight, 0.0f};
    outRotation = normalizedRotation;
    outVelocity = ToGlmVec3(record->character->GetLinearVelocity(true));
    return true;
}

MoveResult3D JoltCharacterBridge::PostSimulation(CharacterHandle3D handle, float fixedDt,
                                                 float maxSeparationDistance) {
    MoveResult3D result;
    if (m_Impl == nullptr || m_Impl->world == nullptr || m_Impl->world->m_Impl == nullptr) {
        return result;
    }
    Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr || record->character == nullptr) {
        return result;
    }
    JoltWorld3D::Impl& world = *m_Impl->world->m_Impl;
    JPH::Character* character = record->character;
    const float separation = std::isfinite(maxSeparationDistance) && maxSeparationDistance >= 0.0f
                                 ? maxSeparationDistance
                                 : 0.0f;
    character->PostSimulation(separation, true);

    JPH::RVec3 foot;
    JPH::Quat joltRotation;
    character->GetPositionAndRotation(foot, joltRotation, true);
    const JPH::Vec3 linearVelocity = character->GetLinearVelocity(true);
    const glm::quat rotation = glm::normalize(ToGlmQuat(joltRotation));

    JPH::CharacterBase::EGroundState state = character->GetGroundState();
    JPH::Vec3 groundNormal = character->GetGroundNormal();
    JPH::Vec3 groundVelocity = character->GetGroundVelocity();
    JPH::RVec3 groundPosition = character->GetGroundPosition();
    const JPH::BodyID groundBodyId = character->GetGroundBodyID();
    u64 groundUserData = character->GetGroundUserData();

    if (state == JPH::CharacterBase::EGroundState::NotSupported) {
        groundNormal = JPH::Vec3::sZero();
        groundVelocity = JPH::Vec3::sZero();
        groundPosition = JPH::RVec3::sZero();
        groundUserData = 0;
    }

    // PostSimulation 的地面检测不识别 layer/mask 组过滤：这里按同一口径复核，
    // 地面体不满足 (ground.layer & char.mask) && (ground.mask & char.layer) 时按空中处理。
    if (state != JPH::CharacterBase::EGroundState::InAir &&
        state != JPH::CharacterBase::EGroundState::NotSupported) {
        bool validGround = false;
        if (!groundBodyId.IsInvalid()) {
            const JPH::BodyLockRead lock(world.physicsSystem->GetBodyLockInterface(),
                                         groundBodyId);
            if (lock.Succeeded()) {
                const JPH::Body& body = lock.GetBody();
                const JPH::CollisionGroup& group = body.GetCollisionGroup();
                validGround = !body.IsSensor() &&
                              (group.GetGroupID() & (record->mask & ~record->layer)) != 0 &&
                              (group.GetSubGroupID() & record->layer) != 0;
                if (validGround) {
                    groundUserData = body.GetUserData();
                }
            }
        }
        const glm::vec3 normalGlm = ToGlmVec3(groundNormal);
        const float normalLength = glm::length(normalGlm);
        if (!validGround || !std::isfinite(normalLength) || normalLength <= 1.0e-5f) {
            state = JPH::CharacterBase::EGroundState::InAir;
            groundNormal = JPH::Vec3::sZero();
            groundVelocity = JPH::Vec3::sZero();
            groundPosition = JPH::RVec3::sZero();
            groundUserData = 0;
        } else {
            // 以组件 slopeLimit 口径复核可站立/陡坡（Jolt 对 0° 会视为关闭最大坡角）。
            const glm::vec3 n = normalGlm / normalLength;
            const bool walkable = n.y >= record->cosSlopeLimit - 1.0e-4f;
            state = walkable ? JPH::CharacterBase::EGroundState::OnGround
                             : JPH::CharacterBase::EGroundState::OnSteepGround;
            groundNormal = ToJoltVec3(n);
        }
    }

    result.position =
        ToGlmVec3(foot) + rotation * glm::vec3{0.0f, record->halfHeight, 0.0f};
    result.rotation = rotation;
    result.linearVelocity = ToGlmVec3(linearVelocity);
    switch (state) {
        case JPH::CharacterBase::EGroundState::OnGround:
            result.groundState = CharacterGroundState3D::OnGround;
            break;
        case JPH::CharacterBase::EGroundState::OnSteepGround:
            result.groundState = CharacterGroundState3D::OnSteepGround;
            break;
        case JPH::CharacterBase::EGroundState::NotSupported:
            result.groundState = CharacterGroundState3D::NotSupported;
            break;
        case JPH::CharacterBase::EGroundState::InAir:
            result.groundState = CharacterGroundState3D::InAir;
            break;
    }
    result.grounded = result.groundState == CharacterGroundState3D::OnGround;
    result.supported = result.grounded ||
                       result.groundState == CharacterGroundState3D::OnSteepGround;
    result.contact = result.supported;
    result.groundNormal = ToGlmVec3(groundNormal).length() > 1.0e-6f
                              ? ToGlmVec3(groundNormal)
                              : glm::vec3{0.0f, 1.0f, 0.0f};
    result.groundVelocity = ToGlmVec3(groundVelocity);
    result.groundPosition = ToGlmVec3(groundPosition);
    result.groundBody = result.supported ? UnpackHandle(groundUserData) : BodyHandle{};
    result.platformDelta = (std::isfinite(fixedDt) && fixedDt > 0.0f)
                               ? result.groundVelocity * fixedDt
                               : glm::vec3{0.0f, 0.0f, 0.0f};
    if (result.grounded) {
        result.collisionFlags |= character3d_detail::kCollisionFlagGrounded;
    }
    if (result.groundState == CharacterGroundState3D::OnSteepGround) {
        result.collisionFlags |= character3d_detail::kCollisionFlagSteep;
    }
    if (result.contact) {
        result.collisionFlags |= character3d_detail::kCollisionFlagContact;
    }
    record->lastResult = result;
    return result;
}

MoveResult3D JoltCharacterBridge::GetLastResult(CharacterHandle3D handle) const {
    MoveResult3D result;
    if (m_Impl == nullptr) {
        return result;
    }
    const Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr) {
        return result;
    }
    return record->lastResult;
}

bool JoltCharacterBridge::SweepCharacter(CharacterHandle3D handle,
                                         const glm::vec3& startCenter,
                                         const glm::quat& rotation,
                                         const glm::vec3& displacement, HitInfo3D& out) const {
    if (m_Impl == nullptr || m_Impl->world == nullptr || m_Impl->world->m_Impl == nullptr) {
        return false;
    }
    const Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr || record->character == nullptr || !FiniteVec3(startCenter) ||
        !FiniteVec3(displacement)) {
        return false;
    }
    const float displacementLength = glm::length(displacement);
    if (!std::isfinite(displacementLength) || !(displacementLength > 1.0e-6f)) {
        return false;
    }
    glm::quat normalized;
    if (!NormalizeQuat(rotation, normalized)) {
        return false;
    }
    JoltWorld3D::Impl& world = *m_Impl->world->m_Impl;
    if (world.physicsSystem == nullptr) {
        return false;
    }
    // 通过 Character::GetTransformedShape 取角色胶囊形状（与角色当前形状一致），
    // 再以调用方指定的起点/朝向构造世界 sweep。
    const JPH::TransformedShape transformed = record->character->GetTransformedShape(true);
    const JPH::Shape* shape = transformed.mShape.GetPtr();
    if (shape == nullptr) {
        return false;
    }
    const glm::vec3 foot =
        startCenter - normalized * glm::vec3{0.0f, record->halfHeight, 0.0f};
    const JPH::RMat44 worldTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(normalized), ToJoltRVec3(foot));
    const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(
        shape, JPH::Vec3::sReplicate(1.0f), worldTransform, ToJoltVec3(displacement));
    const JPH::RVec3 baseOffset = ToJoltRVec3(startCenter);
    JPH::ShapeCastSettings castSettings;
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    const CharacterQueryBodyFilter bodyFilter(record->layer, record->mask,
                                              PackHandle(record->eventBody));
    world.physicsSystem->GetNarrowPhaseQuery().CastShape(cast, castSettings, baseOffset,
                                                         collector, {}, {}, bodyFilter);
    if (!collector.HadHit()) {
        return false;
    }
    const JPH::ShapeCastResult& hit = collector.mHit;
    const JPH::BodyLockRead lock(world.physicsSystem->GetBodyLockInterface(), hit.mBodyID2);
    if (!lock.Succeeded()) {
        return false;
    }
    const JPH::Body& body = lock.GetBody();
    const BodyHandle bodyHandle = UnpackHandle(body.GetUserData());
    out = HitInfo3D{};
    out.body = bodyHandle;
    if (const JoltWorld3D::Impl::BodyRecord* bodyRecord = world.bodies.Get(bodyHandle);
        bodyRecord != nullptr && bodyRecord->id == hit.mBodyID2) {
        out.shape = bodyRecord->activeShape;
    }
    out.fraction = std::clamp(hit.mFraction, 0.0f, 1.0f);
    out.distance = out.fraction * displacementLength;
    out.point = ToGlmVec3(baseOffset + JPH::RVec3(hit.mContactPointOn2));
    out.normal = ToGlmVec3(-hit.mPenetrationAxis.NormalizedOr(JPH::Vec3::sZero()));
    return true;
}

usize JoltCharacterBridge::OverlapCharacter(CharacterHandle3D handle, const glm::vec3& center,
                                            const glm::quat& rotation, HitInfo3D* out,
                                            usize capacity) const {
    if (m_Impl == nullptr || m_Impl->world == nullptr || m_Impl->world->m_Impl == nullptr ||
        out == nullptr || capacity == 0 || !FiniteVec3(center)) {
        return 0;
    }
    const Impl::Record* record = m_Impl->characters.Get(handle);
    if (record == nullptr || record->character == nullptr) {
        return 0;
    }
    glm::quat normalized;
    if (!NormalizeQuat(rotation, normalized)) {
        return 0;
    }
    JoltWorld3D::Impl& world = *m_Impl->world->m_Impl;
    if (world.physicsSystem == nullptr) {
        return 0;
    }
    const JPH::TransformedShape transformed = record->character->GetTransformedShape(true);
    const JPH::Shape* shape = transformed.mShape.GetPtr();
    if (shape == nullptr) {
        return 0;
    }
    const glm::vec3 foot =
        center - normalized * glm::vec3{0.0f, record->halfHeight, 0.0f};
    const JPH::RMat44 worldTransform =
        JPH::RMat44::sRotationTranslation(ToJoltQuat(normalized), ToJoltRVec3(foot));
    const JPH::RMat44 comTransform = worldTransform.PreTranslated(shape->GetCenterOfMass());
    const JPH::RVec3 baseOffset = ToJoltRVec3(center);
    JPH::CollideShapeSettings collideSettings;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    const CharacterQueryBodyFilter bodyFilter(record->layer, record->mask,
                                              PackHandle(record->eventBody));
    world.physicsSystem->GetNarrowPhaseQuery().CollideShape(
        shape, JPH::Vec3::sReplicate(1.0f), comTransform, collideSettings, baseOffset, collector,
        {}, {}, bodyFilter);
    collector.Sort();

    usize count = 0;
    for (const JPH::CollideShapeResult& hit : collector.mHits) {
        if (count >= capacity) {
            break;
        }
        const JPH::BodyLockRead lock(world.physicsSystem->GetBodyLockInterface(), hit.mBodyID2);
        if (!lock.Succeeded()) {
            continue;
        }
        const JPH::Body& body = lock.GetBody();
        const BodyHandle bodyHandle = UnpackHandle(body.GetUserData());
        HitInfo3D info;
        info.body = bodyHandle;
        if (const JoltWorld3D::Impl::BodyRecord* bodyRecord = world.bodies.Get(bodyHandle);
            bodyRecord != nullptr && bodyRecord->id == hit.mBodyID2) {
            info.shape = bodyRecord->activeShape;
        }
        info.point = ToGlmVec3(baseOffset + JPH::RVec3(hit.mContactPointOn2));
        const glm::vec3 delta = info.point - center;
        const float deltaLength = glm::length(delta);
        info.normal = deltaLength > 1.0e-4f ? delta / deltaLength : glm::vec3{0.0f};
        info.distance = 0.0f;
        info.fraction = 0.0f;
        out[count++] = info;
    }
    return count;
}

} // namespace gs
