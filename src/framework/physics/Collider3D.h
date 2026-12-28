#pragma once

#include <string_view>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include "core/Types.h"
#include "framework/Component.h"
#include "physics/PhysicsTypes.h"

namespace gs {

// ---- Collider3D -------------------------------------------------------------
// 3D 碰撞形状（M9.4/M17.5）：box / sphere / capsule / cylinder / plane /
// mesh（凸包近似）/ concave_mesh（静态凹三角网格）；
// size 是盒子的**全尺寸**（半尺寸在构造 ShapeDesc3D 时除以 2）。
// capsule/cylinder：radius + height（总高，轴向为局部 Y）。
// plane：planeNormal 为外侧法线，实心半空间为 dot(normal, p) <= planeDistance；
//        仅兼容静态刚体。
// mesh：meshVertices（局部坐标）+ meshIndices（每 3 个构成一个三角形）；
//       M9 后端以**凸包近似**建形状，仅兼容静态/运动学刚体。
// concave_mesh：同 mesh 字段，但后端按索引直接构建凹三角网格（Jolt MeshShape，
//       三角形 CCW），仅兼容静态刚体。
// offset / rotation 是形状相对实体 Transform 的局部偏移与旋转（四元数直映射）。
class Collider3D final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "Collider3D"; }

    ShapeType3D shape = ShapeType3D::Box;
    glm::vec3 size{1.0f, 1.0f, 1.0f};
    float radius = 0.5f;
    float height = 1.0f;
    glm::vec3 planeNormal{0.0f, 1.0f, 0.0f};
    float planeDistance = 0.0f;
    std::vector<glm::vec3> meshVertices;
    std::vector<u32> meshIndices;
    glm::vec3 offset{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    bool isTrigger = false;
    u32 layer = 0xFFFFFFFFu;
    u32 mask = 0xFFFFFFFFu;
    float density = 1.0f;
    float friction = 0.5f;
    float restitution = 0.0f;

    [[nodiscard]] ShapeDesc3D ToShapeDesc3D() const noexcept;
    [[nodiscard]] static bool ValidateShape(const ShapeDesc3D& desc) noexcept;
    [[nodiscard]] static const char* ShapeName(ShapeType3D type) noexcept;
    [[nodiscard]] static bool ParseShape(std::string_view text, ShapeType3D& out) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs
