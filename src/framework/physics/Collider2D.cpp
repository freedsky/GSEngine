#include "framework/physics/Collider2D.h"

#include <cmath>
#include <string>
#include <utility>

#include "core/Log.h"
#include "framework/Components.h"
#include "framework/physics/PhysicsComponentJson.h"

namespace gs {
namespace {

constexpr float kGeometryEpsilon = 1.0e-6f;

float Cross2D(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool FiniteVec2(const glm::vec2& value) {
    return std::isfinite(value.x) && std::isfinite(value.y);
}

void ClearVertices(glm::vec2* dst, u8& count) {
    count = 0;
    for (u8 i = 0; i < Collider2D::kMaxPolygonVertices; ++i) {
        dst[i] = glm::vec2{0.0f, 0.0f};
    }
}

// 顶点表逐项严格校验；脏数据只清空该字段（保留默认空表）并告警，不影响其它字段。
void ReadVerticesLenient(const nlohmann::json& in, glm::vec2* dst, u8& count) {
    ClearVertices(dst, count);
    const auto it = in.find("vertices");
    if (it == in.end()) {
        return;
    }
    if (!it->is_array() || it->size() > Collider2D::kMaxPolygonVertices) {
        physics_json::WarnInvalidField("Collider2D", "vertices");
        return;
    }
    std::vector<glm::vec2> parsed;
    parsed.reserve(it->size());
    for (const auto& item : *it) {
        if (!item.is_array() || item.size() != 2 || !item[0].is_number() ||
            !item[1].is_number()) {
            physics_json::WarnInvalidField("Collider2D", "vertices");
            return;
        }
        const double x = item[0].get<double>();
        const double y = item[1].get<double>();
        const float fx = static_cast<float>(x);
        const float fy = static_cast<float>(y);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(fx) ||
            !std::isfinite(fy)) {
            physics_json::WarnInvalidField("Collider2D", "vertices");
            return;
        }
        parsed.emplace_back(fx, fy);
    }
    count = static_cast<u8>(parsed.size());
    for (u8 i = 0; i < count; ++i) {
        dst[i] = parsed[i];
    }
}

void WriteVertices(nlohmann::json& out, const char* key, const glm::vec2* vertices, u8 count) {
    out[key] = nlohmann::json::array();
    for (u8 i = 0; i < count; ++i) {
        out[key].push_back(nlohmann::json::array({vertices[i].x, vertices[i].y}));
    }
}

nlohmann::json ShapeToJson(const ShapeDesc2D& desc) {
    nlohmann::json out;
    out["shape"] = Collider2D::ShapeName(desc.type);
    const float sizeValues[2] = {desc.halfExtents.x * 2.0f, desc.halfExtents.y * 2.0f};
    component_detail::WriteFloats(out, "size", sizeValues, 2);
    out["radius"] = desc.radius;
    out["height"] = desc.height;
    WriteVertices(out, "vertices", desc.vertices, desc.vertexCount);
    const float offsetValues[2] = {desc.offset.x, desc.offset.y};
    component_detail::WriteFloats(out, "offset", offsetValues, 2);
    out["radians"] = desc.radians;
    out["isTrigger"] = desc.isTrigger;
    out["layer"] = desc.filter.layer;
    out["mask"] = desc.filter.mask;
    out["density"] = desc.density;
    out["friction"] = desc.friction;
    out["restitution"] = desc.restitution;
    return out;
}

// 逐字段容错读取一个形状对象（主形状或 extraShapes 项）。
// 未知形状/非法几何保留默认（Box 32×32）；polygon 顶点非法/非凸则回退默认 Box 几何。
void ReadShapeFields(const nlohmann::json& in, ShapeDesc2D& desc) {
    if (const auto it = in.find("shape"); it != in.end()) {
        if (!it->is_string()) {
            physics_json::WarnInvalidField("Collider2D", "shape");
        } else {
            const std::string text = it->get<std::string>();
            ShapeType2D parsed = desc.type;
            if (Collider2D::ParseShape(text, parsed)) {
                desc.type = parsed;
            } else {
                GS_LOG_WARN("Collider2D: 字段 'shape' 值 '{}' 未知，保留默认 '{}'", text,
                            Collider2D::ShapeName(desc.type));
            }
        }
    }
    glm::vec2 sizeValue{desc.halfExtents.x * 2.0f, desc.halfExtents.y * 2.0f};
    if (physics_json::ReadVec2Checked(
            in, "Collider2D", "size", sizeValue,
            [](const glm::vec2& value) {
                return std::isfinite(value.x) && std::isfinite(value.y) && value.x > 0.0f &&
                       value.y > 0.0f;
            },
            "x/y > 0")) {
        desc.halfExtents = sizeValue * 0.5f;
    }
    float value = desc.radius;
    if (physics_json::ReadFloatChecked(
            in, "Collider2D", "radius", value,
            [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0")) {
        desc.radius = value;
    }
    value = desc.height;
    if (physics_json::ReadFloatChecked(
            in, "Collider2D", "height", value,
            [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0")) {
        desc.height = value;
    }
    ReadVerticesLenient(in, desc.vertices, desc.vertexCount);
    glm::vec2 offsetValue{desc.offset.x, desc.offset.y};
    if (physics_json::ReadVec2Field(in, "Collider2D", "offset", offsetValue)) {
        desc.offset = offsetValue;
    }
    value = desc.radians;
    if (physics_json::ReadFloatField(in, "Collider2D", "radians", value)) {
        desc.radians = value;
    }
    if (in.find("isTrigger") != in.end()) {
        physics_json::ReadBoolField(in, "Collider2D", "isTrigger", desc.isTrigger);
    } else if (in.find("trigger") != in.end()) {
        physics_json::ReadBoolField(in, "Collider2D", "trigger", desc.isTrigger);
    }
    u32 layerValue = desc.filter.layer;
    if (physics_json::ReadU32Field(in, "Collider2D", "layer", layerValue)) {
        desc.filter.layer = layerValue;
    }
    u32 maskValue = desc.filter.mask;
    if (physics_json::ReadU32Field(in, "Collider2D", "mask", maskValue)) {
        desc.filter.mask = maskValue;
    }
    const auto readMaterial = [&](const char* key, float& dst) {
        float parsed = dst;
        if (physics_json::ReadFloatChecked(
                in, "Collider2D", key, parsed,
                [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0")) {
            dst = parsed;
        }
    };
    readMaterial("density", desc.density);
    readMaterial("friction", desc.friction);
    readMaterial("restitution", desc.restitution);

    // 主形状类型对应的几何字段兜底：polygon 非法/退化时回退默认 Box。
    if (!Collider2D::ValidateShape(desc)) {
        if (desc.type == ShapeType2D::Polygon) {
            GS_LOG_WARN("Collider2D: 字段 'vertices' 多边形非法或退化，回退默认 Box 几何");
            desc.type = ShapeType2D::Box;
            desc.halfExtents = glm::vec2{16.0f, 16.0f};
            ClearVertices(desc.vertices, desc.vertexCount);
        }
    }
}

} // namespace

const char* Collider2D::ShapeName(ShapeType2D type) noexcept {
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

bool Collider2D::ParseShape(std::string_view text, ShapeType2D& out) noexcept {
    if (text == "box") {
        out = ShapeType2D::Box;
        return true;
    }
    if (text == "circle") {
        out = ShapeType2D::Circle;
        return true;
    }
    if (text == "capsule") {
        out = ShapeType2D::Capsule;
        return true;
    }
    if (text == "polygon") {
        out = ShapeType2D::Polygon;
        return true;
    }
    return false;
}

bool Collider2D::IsConvexPolygon(const glm::vec2* points, u8 count) noexcept {
    if (points == nullptr || count < 3 || count > kMaxPolygonVertices) {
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

    // 所有相邻三点必须同向且非共线；顺/逆时针都接受，由后端凸包统一绕序。
    bool allPositive = true;
    bool allNegative = true;
    for (u8 i = 0; i < count; ++i) {
        const glm::vec2& a = points[i];
        const glm::vec2& b = points[(i + 1) % count];
        const glm::vec2& c = points[(i + 2) % count];
        const float cross = Cross2D(a, b, c);
        if (std::fabs(cross) <= kGeometryEpsilon) {
            return false; // 共线/退化
        }
        if (cross > 0.0f) {
            allNegative = false;
        } else {
            allPositive = false;
        }
    }
    if (!allPositive && !allNegative) {
        return false; // 凹多边形
    }

    // 非相邻边不得相交（排除星形/自交顶点顺序）。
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

bool Collider2D::ValidateShape(const ShapeDesc2D& desc) noexcept {
    if (!FiniteVec2(desc.offset) || !std::isfinite(desc.radians) ||
        !std::isfinite(desc.density) || !std::isfinite(desc.friction) ||
        !std::isfinite(desc.restitution) || desc.density < 0.0f || desc.friction < 0.0f ||
        desc.restitution < 0.0f) {
        return false;
    }
    switch (desc.type) {
        case ShapeType2D::Box:
            return FiniteVec2(desc.halfExtents) && desc.halfExtents.x > 0.0f &&
                   desc.halfExtents.y > 0.0f;
        case ShapeType2D::Circle:
            return std::isfinite(desc.radius) && desc.radius > 0.0f;
        case ShapeType2D::Capsule:
            return std::isfinite(desc.radius) && desc.radius > 0.0f &&
                   std::isfinite(desc.height) && desc.height > 0.0f;
        case ShapeType2D::Polygon:
            return IsConvexPolygon(desc.vertices, desc.vertexCount);
    }
    return false;
}

ShapeDesc2D Collider2D::ToShapeDesc2D() const noexcept {
    ShapeDesc2D desc;
    desc.type = shape;
    desc.halfExtents = size * 0.5f;
    desc.radius = radius;
    desc.height = height;
    desc.vertexCount = vertexCount <= kMaxPolygonVertices ? vertexCount : 0;
    for (usize i = 0; i < desc.vertexCount; ++i) {
        desc.vertices[i] = vertices[i];
    }
    desc.offset = offset;
    desc.radians = radians;
    desc.density = density;
    desc.friction = friction;
    desc.restitution = restitution;
    desc.isTrigger = isTrigger;
    desc.filter.layer = layer;
    desc.filter.mask = mask;
    return desc;
}

std::vector<ShapeDesc2D> Collider2D::ToShapeDescs2D() const {
    std::vector<ShapeDesc2D> result;
    result.reserve(1 + extraShapes.size());
    result.push_back(ToShapeDesc2D());
    result.insert(result.end(), extraShapes.begin(), extraShapes.end());
    return result;
}

void Collider2D::ToJson(nlohmann::json& out) const {
    out["shape"] = ShapeName(shape);
    const float sizeValues[2] = {size.x, size.y};
    component_detail::WriteFloats(out, "size", sizeValues, 2);
    out["radius"] = radius;
    out["height"] = height;
    WriteVertices(out, "vertices", vertices, vertexCount);
    const float offsetValues[2] = {offset.x, offset.y};
    component_detail::WriteFloats(out, "offset", offsetValues, 2);
    out["radians"] = radians;
    out["isTrigger"] = isTrigger;
    out["layer"] = layer;
    out["mask"] = mask;
    out["density"] = density;
    out["friction"] = friction;
    out["restitution"] = restitution;
    out["extraShapes"] = nlohmann::json::array();
    for (const ShapeDesc2D& extra : extraShapes) {
        out["extraShapes"].push_back(ShapeToJson(extra));
    }
}

bool Collider2D::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        GS_LOG_WARN("Collider2D: JSON 不是对象，拒绝加载");
        return false;
    }
    ShapeDesc2D primary;
    ReadShapeFields(in, primary);
    if (!ValidateShape(primary)) {
        GS_LOG_WARN("Collider2D: 主形状仍非法，整体回退默认 Box 几何");
        primary = ShapeDesc2D{};
    }

    std::vector<ShapeDesc2D> parsedExtras;
    if (const auto it = in.find("extraShapes"); it != in.end()) {
        if (!it->is_array()) {
            physics_json::WarnInvalidField("Collider2D", "extraShapes");
        } else {
            parsedExtras.reserve(it->size());
            for (const auto& item : *it) {
                if (!item.is_object()) {
                    GS_LOG_WARN("Collider2D: extraShapes 项不是对象，已跳过");
                    continue;
                }
                ShapeDesc2D extra;
                ReadShapeFields(item, extra);
                if (!ValidateShape(extra)) {
                    GS_LOG_WARN("Collider2D: extraShapes 项非法，已跳过");
                    continue;
                }
                parsedExtras.push_back(extra);
            }
        }
    }

    shape = primary.type;
    size = primary.halfExtents * 2.0f;
    radius = primary.radius;
    height = primary.height;
    vertexCount = primary.vertexCount;
    for (usize i = 0; i < kMaxPolygonVertices; ++i) {
        vertices[i] = i < vertexCount ? primary.vertices[i] : glm::vec2{0.0f, 0.0f};
    }
    offset = primary.offset;
    radians = primary.radians;
    isTrigger = primary.isTrigger;
    layer = primary.filter.layer;
    mask = primary.filter.mask;
    density = primary.density;
    friction = primary.friction;
    restitution = primary.restitution;
    extraShapes = std::move(parsedExtras);
    return true;
}

} // namespace gs
