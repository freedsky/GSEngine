#pragma once

// ---- 物理层公共数据类型 -----------------------------------------------------
//
// 本文件是 physics 层对外的唯一"词汇表"：接口、组件、后端都只通过这些
// 值类型交流。两条硬约束：
//   1. 不出现任何后端类型（b2BodyId / JPH::BodyID 等一律留在 backend/ 内）；
//   2. 位置/速度/力/冲量全部使用**引擎单位**（2D 像素、3D 米），
//      与后端的单位换算只在各后端的 Conv 头文件里发生一次。

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "core/SlotMap.h"
#include "core/Types.h"

namespace gs {

// 物理体/形状句柄：复用 core/SlotMap 的世代句柄。
// 后端的原生 id 不出 backend 目录，这里只暴露引擎自绘句柄。
using BodyHandle = Handle;
using ShapeId = Handle;
using JointHandle = Handle;

enum class BodyType : u8 {
    Static,
    Dynamic,
    Kinematic,
};

enum class ShapeType2D : u8 {
    Box,
    Circle,
    Capsule,
    Polygon,
};

enum class ShapeType3D : u8 {
    Box,
    Sphere,
    Capsule,
    Cylinder,
    Plane,
    Mesh,
    ConcaveMesh, // M17.5：静态凹三角网格（Jolt MeshShape，CCW 单面）
};

[[nodiscard]] inline constexpr bool IsTriangleMeshShape(ShapeType3D type) noexcept {
    return type == ShapeType3D::Mesh || type == ShapeType3D::ConcaveMesh;
}

// 碰撞过滤（§4.4）：两体碰撞条件 = (A.layer & B.mask) && (B.layer & A.mask)。
// 默认全 1 全碰（保守兼容，玩法层自己收紧）；到后端 filter 的翻译在 backend 内。
struct CollisionFilter {
    u32 layer = 0xFFFFFFFFu;
    u32 mask = 0xFFFFFFFFu;
};

// ---- 2D ---------------------------------------------------------------------

struct ShapeDesc2D {
    ShapeType2D type = ShapeType2D::Box;

    // Box：半宽半高（局部坐标，单位像素）
    glm::vec2 halfExtents{16.0f, 16.0f};
    // Circle / Capsule：半径（像素）
    float radius = 16.0f;
    // Capsule：总高（含两端半球，像素）；圆心间距 = max(height - 2*radius, 0)
    float height = 32.0f;
    // Polygon：凸多边形顶点（局部坐标，最多 8 点；后端校验凸性，非法拒绝）
    static constexpr usize kMaxPolygonVertices = 8;
    glm::vec2 vertices[kMaxPolygonVertices]{};
    u8 vertexCount = 0;

    // 形状相对刚体的局部偏移与旋转（弧度）
    glm::vec2 offset{0.0f, 0.0f};
    float radians = 0.0f;

    // 材质/质量属性
    float density = 1.0f;
    float friction = 0.5f;
    float restitution = 0.0f;
    bool isTrigger = false;

    CollisionFilter filter;
};

struct BodyDesc2D {
    BodyType type = BodyType::Static;
    glm::vec2 position{0.0f, 0.0f};
    float radians = 0.0f;
    glm::vec2 linearVelocity{0.0f, 0.0f};
    float angularVelocity = 0.0f;
    float linearDamping = 0.0f;
    float angularDamping = 0.0f;
    float gravityScale = 1.0f;
    bool fixedRotation = false;
    bool lockLinearX = false; // 锁 X 轴平移
    bool lockLinearY = false; // 锁 Y 轴平移
    bool bullet = false; // 高速 CCD，角色控制器会用到
    // 显式质量覆盖（kg，Box2D 单位制）：<=0 表示由 density 自动计算
    float mass = 0.0f;
};

struct BodyState2D {
    glm::vec2 position{0.0f, 0.0f};
    float radians = 0.0f;
    glm::vec2 linearVelocity{0.0f, 0.0f};
    float angularVelocity = 0.0f;
};

struct Ray2D {
    glm::vec2 origin{0.0f, 0.0f};
    glm::vec2 direction{1.0f, 0.0f};
};

struct HitInfo2D {
    BodyHandle body;
    ShapeId shape;
    glm::vec2 point{0.0f, 0.0f};
    glm::vec2 normal{0.0f, 0.0f};
    float distance = 0.0f; // 射线命中距离（Overlap 结果为 0）
    float fraction = 0.0f; // 命中比例 0..1（相对射线长度）
};

// 物理世界吐出的一帧事件（begin/end 边沿）。
// trigger 语义统一由 isTrigger 标志区分，不另开事件类；
// point/normal/impulse 只在 Begin 的非 trigger 碰撞上有意义。
struct PhysicsEvent2D {
    enum class Kind : u8 { Begin, End };

    Kind kind = Kind::Begin;
    BodyHandle bodyA;
    BodyHandle bodyB;
    bool isTrigger = false;
    glm::vec2 point{0.0f, 0.0f};
    glm::vec2 normal{0.0f, 0.0f};
    float impulse = 0.0f;
    // 首次接触穿透深度（像素，>0 表示嵌入；仅 Begin 非 trigger 有意义）
    float depth = 0.0f;
};

enum class JointType2D : u8 {
    Distance,
    Revolute,
};

// 关节描述（2D 骨架）：bodyA 为父/锚点体，锚点为刚体局部坐标（像素）。
// distance 的 length/minLength/maxLength 与 motorSpeed 为长度单位（像素、
// 像素/秒）；revolute 的角度与角速度直接是弧度、弧度/秒。
// prismatic 留待 M10 扩展（当前仅 distance/revolute 实装）。
struct JointDesc2D {
    JointType2D type = JointType2D::Distance;
    BodyHandle bodyA;
    BodyHandle bodyB;
    glm::vec2 localAnchorA{0.0f, 0.0f};
    glm::vec2 localAnchorB{0.0f, 0.0f};
    bool collideConnected = false;

    // Distance：length <= 0 时按初始锚点距离自动计算
    float length = 0.0f;
    bool enableSpring = false;
    float hertz = 0.0f;
    float dampingRatio = 0.0f;
    bool enableLimit = false;
    float minLength = 0.0f;
    float maxLength = 0.0f;

    // Revolute
    float targetAngle = 0.0f;
    float lowerAngle = 0.0f;
    float upperAngle = 0.0f;

    // 马达（distance 用 maxMotorForce，revolute 用 maxMotorTorque）
    bool enableMotor = false;
    float maxMotorForce = 0.0f;
    float maxMotorTorque = 0.0f;
    float motorSpeed = 0.0f;
};

// ---- 3D ---------------------------------------------------------------------

struct ShapeDesc3D {
    ShapeType3D type = ShapeType3D::Box;

    // Box：半尺寸（米）
    glm::vec3 halfExtents{0.5f, 0.5f, 0.5f};
    // Sphere / Capsule / Cylinder：半径（米）
    float radius = 0.5f;
    // Capsule / Cylinder：总高（米）；Capsule 圆心间距 = max(height - 2*radius, 0)
    float height = 1.0f;
    // Plane：法线 + 偏移（dot(normal, p) = distance），法线指向实心半空间外侧，
    // 实心半空间为 dot(normal, p) <= distance；仅支持静态体。
    glm::vec3 planeNormal{0.0f, 1.0f, 0.0f};
    float planeDistance = 0.0f;
    // Mesh：凸包近似网格（顶点/索引局部坐标；仅静态/运动学体；M9 以凸包建形状）。
    // ConcaveMesh：凹三角网格（顶点/索引局部坐标；三角形须 CCW；仅静态体；
    // Jolt 后端以 MeshShape 直接构网，索引参与碰撞）。
    const glm::vec3* meshVertices = nullptr;
    const u32* meshIndices = nullptr;
    u32 meshVertexCount = 0;
    u32 meshTriangleCount = 0; // 三角形数；索引个数 = meshTriangleCount * 3

    // 形状相对刚体的局部偏移与旋转（四元数）
    glm::vec3 offset{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};

    float density = 1.0f;
    float friction = 0.5f;
    float restitution = 0.0f;
    bool isTrigger = false;

    CollisionFilter filter;
};

namespace shape3d_detail {

inline constexpr float kQuatLengthSquaredEpsilon = 1.0e-6f;

inline bool FiniteVec3(const glm::vec3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

inline bool FiniteQuat(const glm::quat& value) noexcept {
    return std::isfinite(value.w) && std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

} // namespace shape3d_detail

// 形状数据合法性（纯几何/材质，不依赖后端；Collider3D 与后端共用同一口径）。
inline bool ValidateShapeDesc3D(const ShapeDesc3D& desc) noexcept {
    using namespace shape3d_detail;
    if (!FiniteVec3(desc.offset) || !FiniteQuat(desc.rotation) ||
        !std::isfinite(desc.density) || !std::isfinite(desc.friction) ||
        !std::isfinite(desc.restitution) || desc.density < 0.0f || desc.friction < 0.0f ||
        desc.restitution < 0.0f) {
        return false;
    }
    const float rotationLengthSquared = glm::dot(desc.rotation, desc.rotation);
    if (!std::isfinite(rotationLengthSquared) ||
        !(rotationLengthSquared > kQuatLengthSquaredEpsilon)) {
        return false;
    }
    switch (desc.type) {
        case ShapeType3D::Box:
            return FiniteVec3(desc.halfExtents) && desc.halfExtents.x > 0.0f &&
                   desc.halfExtents.y > 0.0f && desc.halfExtents.z > 0.0f;
        case ShapeType3D::Sphere:
            return std::isfinite(desc.radius) && desc.radius > 0.0f;
        case ShapeType3D::Capsule:
        case ShapeType3D::Cylinder:
            return std::isfinite(desc.radius) && desc.radius > 0.0f &&
                   std::isfinite(desc.height) && desc.height > 0.0f;
        case ShapeType3D::Plane: {
            if (!FiniteVec3(desc.planeNormal) || !std::isfinite(desc.planeDistance)) {
                return false;
            }
            const float normalLengthSquared = glm::dot(desc.planeNormal, desc.planeNormal);
            return std::isfinite(normalLengthSquared) && normalLengthSquared > 1.0e-12f;
        }
        case ShapeType3D::Mesh:
        case ShapeType3D::ConcaveMesh: {
            const u32 minVertices = desc.type == ShapeType3D::Mesh ? 4u : 3u;
            if (desc.meshVertices == nullptr || desc.meshIndices == nullptr ||
                desc.meshVertexCount < minVertices || desc.meshTriangleCount < 1) {
                return false;
            }
            const u64 indexCount = static_cast<u64>(desc.meshTriangleCount) * 3ull;
            if (indexCount > 0xFFFFFFFFull) {
                return false;
            }
            for (u32 i = 0; i < desc.meshVertexCount; ++i) {
                if (!FiniteVec3(desc.meshVertices[i])) {
                    return false;
                }
            }
            for (u64 i = 0; i < indexCount; ++i) {
                if (desc.meshIndices[i] >= desc.meshVertexCount) {
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}

// 形状与刚体类型兼容性：Plane/ConcaveMesh 仅支持静态体；Mesh 不允许动态体
// （允许静态/运动学）。
inline bool IsShapeCompatibleWithBody(ShapeType3D shape, BodyType type) noexcept {
    if (shape == ShapeType3D::Plane || shape == ShapeType3D::ConcaveMesh) {
        return type == BodyType::Static;
    }
    if (shape == ShapeType3D::Mesh) {
        return type != BodyType::Dynamic;
    }
    return true;
}

struct BodyDesc3D {
    BodyType type = BodyType::Static;
    glm::vec3 position{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    glm::vec3 angularVelocity{0.0f, 0.0f, 0.0f};
    float linearDamping = 0.0f;
    float angularDamping = 0.0f;
    float gravityScale = 1.0f;
    bool allowSleep = true;
};

struct BodyState3D {
    glm::vec3 position{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    glm::vec3 angularVelocity{0.0f, 0.0f, 0.0f};
};

struct Ray3D {
    glm::vec3 origin{0.0f, 0.0f, 0.0f};
    glm::vec3 direction{0.0f, 0.0f, -1.0f};
};

struct HitInfo3D {
    BodyHandle body;
    ShapeId shape;
    glm::vec3 point{0.0f, 0.0f, 0.0f};
    glm::vec3 normal{0.0f, 0.0f, 0.0f};
    float distance = 0.0f;
    float fraction = 0.0f;
};

struct PhysicsEvent3D {
    enum class Kind : u8 { Begin, End };

    Kind kind = Kind::Begin;
    BodyHandle bodyA;
    BodyHandle bodyB;
    bool isTrigger = false;
    glm::vec3 point{0.0f, 0.0f, 0.0f};
    glm::vec3 normal{0.0f, 0.0f, 0.0f};
    float impulse = 0.0f;
};

} // namespace gs
