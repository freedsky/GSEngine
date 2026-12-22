#pragma once

#include <string_view>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "core/Types.h"
#include "framework/Component.h"
#include "physics/PhysicsTypes.h"

namespace gs {

struct ShapeDesc2D;

// ---- Collider2D -------------------------------------------------------------
// 2D 碰撞形状（M9.2）：box / circle / capsule / 凸 polygon；
// extraShapes 追加同一刚体的其它形状（复合碰撞体，每个形状独立材质/触发/过滤）。
// size 是盒子的**全尺寸**（半尺寸在构造 ShapeDesc2D 时除以 2），与 BoxCollider 一致。
// offset / radians 是形状相对实体 Transform 的局部偏移与旋转。
class Collider2D final : public Component {
public:
    static constexpr usize kMaxPolygonVertices = ShapeDesc2D::kMaxPolygonVertices;

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "Collider2D"; }

    ShapeType2D shape = ShapeType2D::Box;
    glm::vec2 size{32.0f, 32.0f};
    float radius = 16.0f;
    // Capsule：总高（含两端半球，像素）
    float height = 32.0f;
    // Polygon：凸多边形顶点表（3..8 点）
    glm::vec2 vertices[kMaxPolygonVertices]{};
    u8 vertexCount = 0;
    glm::vec2 offset{0.0f, 0.0f};
    float radians = 0.0f;
    bool isTrigger = false;
    u32 layer = 0xFFFFFFFFu;
    u32 mask = 0xFFFFFFFFu;
    float density = 1.0f;
    float friction = 0.5f;
    float restitution = 0.0f;

    // 复合碰撞体的附加形状（局部坐标相对同一刚体；可单独覆盖材质/触发/过滤）
    std::vector<ShapeDesc2D> extraShapes;

    [[nodiscard]] ShapeDesc2D ToShapeDesc2D() const noexcept;
    // 主形状 + extraShapes（后端按顺序 AddShape）
    [[nodiscard]] std::vector<ShapeDesc2D> ToShapeDescs2D() const;
    [[nodiscard]] static bool IsConvexPolygon(const glm::vec2* points, u8 count) noexcept;
    [[nodiscard]] static bool ValidateShape(const ShapeDesc2D& desc) noexcept;
    [[nodiscard]] static const char* ShapeName(ShapeType2D type) noexcept;
    [[nodiscard]] static bool ParseShape(std::string_view text, ShapeType2D& out) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs
