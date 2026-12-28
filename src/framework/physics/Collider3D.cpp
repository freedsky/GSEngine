#include "framework/physics/Collider3D.h"

#include <cmath>
#include <string>

#include "core/Log.h"
#include "framework/Components.h"
#include "framework/physics/PhysicsComponentJson.h"

namespace gs {
namespace {

void WriteQuat(nlohmann::json& out, const char* key, const glm::quat& value) {
    const float values[4] = {value.x, value.y, value.z, value.w};
    component_detail::WriteFloats(out, key, values, 4);
}

void ReadMeshVerticesLenient(const nlohmann::json& in, std::vector<glm::vec3>& out) {
    out.clear();
    const auto it = in.find("meshVertices");
    if (it == in.end()) {
        return;
    }
    if (!it->is_array()) {
        physics_json::WarnInvalidField("Collider3D", "meshVertices");
        return;
    }
    std::vector<glm::vec3> parsed;
    parsed.reserve(it->size());
    for (const auto& item : *it) {
        if (!item.is_array() || item.size() != 3 || !item[0].is_number() ||
            !item[1].is_number() || !item[2].is_number()) {
            physics_json::WarnInvalidField("Collider3D", "meshVertices");
            return;
        }
        const double values[3] = {item[0].get<double>(), item[1].get<double>(),
                                  item[2].get<double>()};
        const glm::vec3 vertex{static_cast<float>(values[0]), static_cast<float>(values[1]),
                               static_cast<float>(values[2])};
        if (!std::isfinite(values[0]) || !std::isfinite(values[1]) ||
            !std::isfinite(values[2]) || !shape3d_detail::FiniteVec3(vertex)) {
            physics_json::WarnInvalidField("Collider3D", "meshVertices");
            return;
        }
        parsed.push_back(vertex);
    }
    out = std::move(parsed);
}

void ReadMeshIndicesLenient(const nlohmann::json& in, std::vector<u32>& out) {
    out.clear();
    const auto it = in.find("meshIndices");
    if (it == in.end()) {
        return;
    }
    if (!it->is_array()) {
        physics_json::WarnInvalidField("Collider3D", "meshIndices");
        return;
    }
    std::vector<u32> parsed;
    parsed.reserve(it->size());
    for (const auto& item : *it) {
        if (item.is_number_unsigned()) {
            const u64 value = item.get<u64>();
            if (value > 0xFFFFFFFFull) {
                physics_json::WarnInvalidField("Collider3D", "meshIndices");
                return;
            }
            parsed.push_back(static_cast<u32>(value));
        } else if (item.is_number_integer()) {
            const i64 value = item.get<i64>();
            if (value < 0 || value > static_cast<i64>(0xFFFFFFFFu)) {
                physics_json::WarnInvalidField("Collider3D", "meshIndices");
                return;
            }
            parsed.push_back(static_cast<u32>(value));
        } else {
            physics_json::WarnInvalidField("Collider3D", "meshIndices");
            return;
        }
    }
    out = std::move(parsed);
}

// 逐字段容错读取一个形状对象；脏字段记 WARN 保留默认值。
// mesh 数据非法（数组脏/索引非 3 倍数/越界/顶点不足）时清空 mesh 并回退默认 Box。
void ReadShapeFields(const nlohmann::json& in, ShapeDesc3D& desc,
                     std::vector<glm::vec3>& meshVertices, std::vector<u32>& meshIndices) {
    meshVertices.clear();
    meshIndices.clear();
    if (const auto it = in.find("shape"); it != in.end()) {
        if (!it->is_string()) {
            physics_json::WarnInvalidField("Collider3D", "shape");
        } else {
            const std::string text = it->get<std::string>();
            ShapeType3D parsed = desc.type;
            if (Collider3D::ParseShape(text, parsed)) {
                desc.type = parsed;
            } else {
                GS_LOG_WARN("Collider3D: 字段 'shape' 值 '{}' 未知，保留默认 '{}'", text,
                            Collider3D::ShapeName(desc.type));
            }
        }
    }
    glm::vec3 sizeValue{desc.halfExtents.x * 2.0f, desc.halfExtents.y * 2.0f,
                        desc.halfExtents.z * 2.0f};
    if (physics_json::ReadVec3Checked(
            in, "Collider3D", "size", sizeValue,
            [](const glm::vec3& value) {
                return std::isfinite(value.x) && std::isfinite(value.y) &&
                       std::isfinite(value.z) && value.x > 0.0f && value.y > 0.0f &&
                       value.z > 0.0f;
            },
            "x/y/z > 0")) {
        desc.halfExtents = sizeValue * 0.5f;
    }
    float value = desc.radius;
    if (physics_json::ReadFloatChecked(
            in, "Collider3D", "radius", value,
            [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0")) {
        desc.radius = value;
    }
    value = desc.height;
    if (physics_json::ReadFloatChecked(
            in, "Collider3D", "height", value,
            [](float v) { return std::isfinite(v) && v > 0.0f; }, "> 0")) {
        desc.height = value;
    }
    glm::vec3 normalValue{desc.planeNormal.x, desc.planeNormal.y, desc.planeNormal.z};
    if (physics_json::ReadVec3Checked(
            in, "Collider3D", "planeNormal", normalValue,
            [](const glm::vec3& v) {
                return shape3d_detail::FiniteVec3(v) && glm::dot(v, v) > 1.0e-12f;
            },
            "必须为非零向量")) {
        desc.planeNormal = normalValue;
    }
    value = desc.planeDistance;
    if (physics_json::ReadFloatField(in, "Collider3D", "planeDistance", value)) {
        desc.planeDistance = value;
    }

    ReadMeshVerticesLenient(in, meshVertices);
    ReadMeshIndicesLenient(in, meshIndices);
    if (!meshIndices.empty()) {
        bool meshFieldsOk = meshIndices.size() % 3 == 0 && !meshVertices.empty();
        if (meshFieldsOk) {
            for (const u32 index : meshIndices) {
                if (index >= meshVertices.size()) {
                    meshFieldsOk = false;
                    break;
                }
            }
        }
        if (!meshFieldsOk) {
            if (meshIndices.size() % 3 != 0) {
                GS_LOG_WARN("Collider3D: 字段 'meshIndices' 数量不是 3 的倍数，已清空 mesh 数据");
            } else {
                GS_LOG_WARN("Collider3D: mesh 顶点/索引不一致或索引越界，已清空 mesh 数据");
            }
            meshVertices.clear();
            meshIndices.clear();
        }
    }

    glm::vec3 offsetValue{desc.offset.x, desc.offset.y, desc.offset.z};
    if (physics_json::ReadVec3Field(in, "Collider3D", "offset", offsetValue)) {
        desc.offset = offsetValue;
    }
    physics_json::ReadQuatField(in, "Collider3D", "rotation", desc.rotation);
    if (in.find("isTrigger") != in.end()) {
        physics_json::ReadBoolField(in, "Collider3D", "isTrigger", desc.isTrigger);
    } else if (in.find("trigger") != in.end()) {
        physics_json::ReadBoolField(in, "Collider3D", "trigger", desc.isTrigger);
    }
    u32 layerValue = desc.filter.layer;
    if (physics_json::ReadU32Field(in, "Collider3D", "layer", layerValue)) {
        desc.filter.layer = layerValue;
    }
    u32 maskValue = desc.filter.mask;
    if (physics_json::ReadU32Field(in, "Collider3D", "mask", maskValue)) {
        desc.filter.mask = maskValue;
    }
    const auto readMaterial = [&](const char* key, float& dst) {
        float parsed = dst;
        if (physics_json::ReadFloatChecked(
                in, "Collider3D", key, parsed,
                [](float v) { return std::isfinite(v) && v >= 0.0f; }, ">= 0")) {
            dst = parsed;
        }
    };
    readMaterial("density", desc.density);
    readMaterial("friction", desc.friction);
    readMaterial("restitution", desc.restitution);

    desc.meshVertices = meshVertices.empty() ? nullptr : meshVertices.data();
    desc.meshIndices = meshIndices.empty() ? nullptr : meshIndices.data();
    desc.meshVertexCount = static_cast<u32>(meshVertices.size());
    desc.meshTriangleCount = static_cast<u32>(meshIndices.size() / 3);
    if (!Collider3D::ValidateShape(desc)) {
        if (IsTriangleMeshShape(desc.type)) {
            GS_LOG_WARN("Collider3D: {} 几何数据非法（顶点数不足或索引非法），回退默认 Box 几何",
                        Collider3D::ShapeName(desc.type));
            desc.type = ShapeType3D::Box;
            desc.halfExtents = glm::vec3{0.5f, 0.5f, 0.5f};
            desc.meshVertices = nullptr;
            desc.meshIndices = nullptr;
            desc.meshVertexCount = 0;
            desc.meshTriangleCount = 0;
            meshVertices.clear();
            meshIndices.clear();
        } else {
            GS_LOG_WARN("Collider3D: 形状 '{}' 几何字段非法，回退默认 Box 几何",
                        Collider3D::ShapeName(desc.type));
            desc.type = ShapeType3D::Box;
            desc.halfExtents = glm::vec3{0.5f, 0.5f, 0.5f};
            desc.radius = 0.5f;
            desc.height = 1.0f;
            desc.planeNormal = glm::vec3{0.0f, 1.0f, 0.0f};
            desc.planeDistance = 0.0f;
            desc.rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
        }
    }
    desc.meshVertices = nullptr;
    desc.meshIndices = nullptr;
    desc.meshVertexCount = 0;
    desc.meshTriangleCount = 0;
}

} // namespace

const char* Collider3D::ShapeName(ShapeType3D type) noexcept {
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

bool Collider3D::ParseShape(std::string_view text, ShapeType3D& out) noexcept {
    if (text == "box") {
        out = ShapeType3D::Box;
        return true;
    }
    if (text == "sphere") {
        out = ShapeType3D::Sphere;
        return true;
    }
    if (text == "capsule") {
        out = ShapeType3D::Capsule;
        return true;
    }
    if (text == "cylinder") {
        out = ShapeType3D::Cylinder;
        return true;
    }
    if (text == "plane") {
        out = ShapeType3D::Plane;
        return true;
    }
    if (text == "mesh") {
        out = ShapeType3D::Mesh;
        return true;
    }
    if (text == "concave_mesh") {
        out = ShapeType3D::ConcaveMesh;
        return true;
    }
    return false;
}

bool Collider3D::ValidateShape(const ShapeDesc3D& desc) noexcept {
    return ValidateShapeDesc3D(desc);
}

ShapeDesc3D Collider3D::ToShapeDesc3D() const noexcept {
    ShapeDesc3D desc;
    desc.type = shape;
    desc.halfExtents = size * 0.5f;
    desc.radius = radius;
    desc.height = height;
    desc.planeNormal = planeNormal;
    desc.planeDistance = planeDistance;
    if (IsTriangleMeshShape(shape)) {
        desc.meshVertices = meshVertices.data();
        desc.meshIndices = meshIndices.data();
        desc.meshVertexCount = static_cast<u32>(meshVertices.size());
        desc.meshTriangleCount = static_cast<u32>(meshIndices.size() / 3);
    }
    desc.offset = offset;
    desc.rotation = rotation;
    desc.density = density;
    desc.friction = friction;
    desc.restitution = restitution;
    desc.isTrigger = isTrigger;
    desc.filter.layer = layer;
    desc.filter.mask = mask;
    return desc;
}

void Collider3D::ToJson(nlohmann::json& out) const {
    out["shape"] = ShapeName(shape);
    const float sizeValues[3] = {size.x, size.y, size.z};
    component_detail::WriteFloats(out, "size", sizeValues, 3);
    out["radius"] = radius;
    out["height"] = height;
    const float planeNormalValues[3] = {planeNormal.x, planeNormal.y, planeNormal.z};
    component_detail::WriteFloats(out, "planeNormal", planeNormalValues, 3);
    out["planeDistance"] = planeDistance;
    if (!meshVertices.empty()) {
        nlohmann::json vertices = nlohmann::json::array();
        for (const glm::vec3& vertex : meshVertices) {
            vertices.push_back(nlohmann::json::array({vertex.x, vertex.y, vertex.z}));
        }
        out["meshVertices"] = std::move(vertices);
    }
    if (!meshIndices.empty()) {
        out["meshIndices"] = meshIndices;
    }
    const float offsetValues[3] = {offset.x, offset.y, offset.z};
    component_detail::WriteFloats(out, "offset", offsetValues, 3);
    WriteQuat(out, "rotation", rotation);
    out["isTrigger"] = isTrigger;
    out["layer"] = layer;
    out["mask"] = mask;
    out["density"] = density;
    out["friction"] = friction;
    out["restitution"] = restitution;
}

bool Collider3D::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        GS_LOG_WARN("Collider3D: JSON 不是对象，拒绝加载");
        return false;
    }
    ShapeDesc3D primary;
    std::vector<glm::vec3> parsedVertices;
    std::vector<u32> parsedIndices;
    ReadShapeFields(in, primary, parsedVertices, parsedIndices);

    shape = primary.type;
    size = primary.halfExtents * 2.0f;
    radius = primary.radius;
    height = primary.height;
    planeNormal = primary.planeNormal;
    planeDistance = primary.planeDistance;
    meshVertices = std::move(parsedVertices);
    meshIndices = std::move(parsedIndices);
    offset = primary.offset;
    rotation = primary.rotation;
    isTrigger = primary.isTrigger;
    layer = primary.filter.layer;
    mask = primary.filter.mask;
    density = primary.density;
    friction = primary.friction;
    restitution = primary.restitution;
    return true;
}

} // namespace gs
