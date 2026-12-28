#include "editor/ui/PhysicsDrawers.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "imgui.h"

#include "editor/ui/PropertyRegistry.h"
#include "editor/ui/Widgets.h"
#include "framework/Components.h"
#include "framework/physics/CharacterController2D.h"
#include "framework/physics/CharacterController3D.h"
#include "framework/physics/Collider2D.h"
#include "framework/physics/Collider3D.h"
#include "framework/physics/PlatformMover2D.h"
#include "framework/physics/PlatformMover3D.h"
#include "framework/physics/Rigidbody2D.h"
#include "framework/physics/Rigidbody3D.h"

namespace gs::editor {
namespace {

template <class T>
void DrawBodyTypeCombo(T& body, PropertyMode mode, PropertyDrawContext& ctx, const char* label) {
    int index = 1;
    if (body.type == T::Type::Static) {
        index = 0;
    } else if (body.type == T::Type::Kinematic) {
        index = 2;
    }
    const char* items[] = {"static（静态）", "dynamic（动态）", "kinematic（运动学）"};
    if (ImGui::Combo(label, &index, items, 3) && mode == PropertyMode::Edit) {
        body.type = index == 0 ? T::Type::Static
                               : (index == 2 ? T::Type::Kinematic : T::Type::Dynamic);
    }
    widgets::TrackEdit(ctx.edit);
}

void DrawHexU32(const char* label, u32& value, PropertyMode mode, PropertyDrawContext& ctx) {
    u32 edited = value;
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_CharsHexadecimal;
    if (mode != PropertyMode::Edit) {
        flags |= ImGuiInputTextFlags_ReadOnly;
    }
    if (ImGui::InputScalar(label, ImGuiDataType_U32, &edited, nullptr, nullptr, "%08X",
                           flags) &&
        mode == PropertyMode::Edit) {
        value = edited;
    }
    widgets::TrackEdit(ctx.edit);
}

bool DragFloatChecked(const char* label, float& value, float speed, float min, float max,
                      const char* format, PropertyMode mode, PropertyDrawContext& ctx) {
    // ImGui DragFloat 仅在 min < max 时启用边界；这里把 max=0 视为无上限并显式钳制下限。
    const float high = max > min ? max : 3.402823466e+38f;
    float edited = value;
    bool changed = widgets::DragFloatRow(label, &edited, speed, min, high, format);
    if (changed && mode == PropertyMode::Edit) {
        value = std::clamp(edited, min, high);
    } else {
        changed = false;
    }
    widgets::TrackEdit(ctx.edit);
    return changed;
}

void DrawColliderFilterAndMaterial(u32& layer, u32& mask, bool& isTrigger, float& density,
                                   float& friction, float& restitution, PropertyMode mode,
                                   PropertyDrawContext& ctx) {
    DrawHexU32("layer（十六进制）", layer, mode, ctx);
    DrawHexU32("mask（十六进制）", mask, mode, ctx);
    widgets::HintText("碰撞条件: (A.layer & B.mask) && (B.layer & A.mask)");

    bool trigger = isTrigger;
    if (ImGui::Checkbox("isTrigger（触发器）", &trigger) && mode == PropertyMode::Edit) {
        isTrigger = trigger;
    }
    widgets::TrackEdit(ctx.edit);

    DragFloatChecked("密度 density", density, 0.05f, 0.0f, 0.0f, "%.3f", mode, ctx);
    DragFloatChecked("摩擦 friction", friction, 0.05f, 0.0f, 0.0f, "%.3f", mode, ctx);
    DragFloatChecked("弹性 restitution", restitution, 0.05f, 0.0f, 1.0f, "%.3f", mode, ctx);
}

// ---- Rigidbody2D / Rigidbody3D ---------------------------------------------

void DrawRigidbody2D(Rigidbody2D& body, PropertyMode mode, PropertyDrawContext& ctx) {
    DrawBodyTypeCombo(body, mode, ctx, "bodyType");
    DragFloatChecked("重力缩放 gravityScale", body.gravityScale, 0.1f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("线性阻尼 linearDamping", body.linearDamping, 0.05f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("角阻尼 angularDamping", body.angularDamping, 0.05f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);

    const auto drawCheck = [&](const char* label, bool& value) {
        bool edited = value;
        if (ImGui::Checkbox(label, &edited) && mode == PropertyMode::Edit) {
            value = edited;
        }
        widgets::TrackEdit(ctx.edit);
    };
    drawCheck("固定旋转 fixedRotation", body.fixedRotation);
    drawCheck("锁定 X 轴位移 lockLinearX", body.lockLinearX);
    drawCheck("锁定 Y 轴位移 lockLinearY", body.lockLinearY);
    drawCheck("连续碰撞 bullet", body.bullet);

    DragFloatChecked("质量覆盖 mass（0=按密度自动）", body.mass, 0.1f, 0.0f, 0.0f, "%.2f",
                     mode, ctx);
    widgets::HintText("无 Collider2D 时不会建物理体；与 CharacterController2D 互斥");
}

void DrawRigidbody3D(Rigidbody3D& body, PropertyMode mode, PropertyDrawContext& ctx) {
    DrawBodyTypeCombo(body, mode, ctx, "bodyType");
    DragFloatChecked("重力缩放 gravityScale", body.gravityScale, 0.1f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("线性阻尼 linearDamping", body.linearDamping, 0.05f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("角阻尼 angularDamping", body.angularDamping, 0.05f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    bool allowSleep = body.allowSleep;
    if (ImGui::Checkbox("允许休眠 allowSleep", &allowSleep) && mode == PropertyMode::Edit) {
        body.allowSleep = allowSleep;
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("无 Collider3D 时不会建物理体；与 CharacterController3D 互斥");
}

// ---- Collider2D ------------------------------------------------------------

int Shape2DIndex(ShapeType2D type) {
    switch (type) {
        case ShapeType2D::Box:
            return 0;
        case ShapeType2D::Circle:
            return 1;
        case ShapeType2D::Capsule:
            return 2;
        case ShapeType2D::Polygon:
            return 3;
    }
    return 0;
}

void GeneratePolygon(Collider2D& collider, u8 count) {
    count = static_cast<u8>(std::clamp<int>(count, 3, static_cast<int>(Collider2D::kMaxPolygonVertices)));
    float rx = std::max(collider.size.x * 0.5f, 4.0f);
    float ry = std::max(collider.size.y * 0.5f, 4.0f);
    if (Collider2D::IsConvexPolygon(collider.vertices, collider.vertexCount)) {
        float maxX = 0.0f;
        float maxY = 0.0f;
        for (u8 i = 0; i < collider.vertexCount; ++i) {
            maxX = std::max(maxX, std::fabs(collider.vertices[i].x));
            maxY = std::max(maxY, std::fabs(collider.vertices[i].y));
        }
        if (maxX > 0.0f && maxY > 0.0f) {
            rx = maxX;
            ry = maxY;
        }
    }
    constexpr float kPi = 3.14159265358979323846f;
    for (u8 i = 0; i < count; ++i) {
        const float angle = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(count);
        collider.vertices[i] = glm::vec2{std::cos(angle) * rx, std::sin(angle) * ry};
    }
    for (u8 i = count; i < Collider2D::kMaxPolygonVertices; ++i) {
        collider.vertices[i] = glm::vec2{0.0f, 0.0f};
    }
    collider.vertexCount = count;
}

void DrawCollider2D(Collider2D& collider, PropertyMode mode, PropertyDrawContext& ctx) {
    int shapeIndex = Shape2DIndex(collider.shape);
    const char* shapeItems[] = {"box（矩形）", "circle（圆）", "capsule（胶囊）",
                                "polygon（凸多边形）"};
    if (ImGui::Combo("形状 shape", &shapeIndex, shapeItems, 4) && mode == PropertyMode::Edit) {
        switch (shapeIndex) {
            case 0:
                collider.shape = ShapeType2D::Box;
                break;
            case 1:
                collider.shape = ShapeType2D::Circle;
                break;
            case 2:
                collider.shape = ShapeType2D::Capsule;
                break;
            case 3:
                collider.shape = ShapeType2D::Polygon;
                if (!Collider2D::IsConvexPolygon(collider.vertices, collider.vertexCount)) {
                    GeneratePolygon(collider, collider.vertexCount >= 3 ? collider.vertexCount : 4);
                }
                break;
        }
    }
    widgets::TrackEdit(ctx.edit);

    switch (collider.shape) {
        case ShapeType2D::Box: {
            float size[2] = {collider.size.x, collider.size.y};
            if (widgets::DragFloat2Row("尺寸 size", size, 1.0f, 0.01f, 0.0f, "%.1f") &&
                mode == PropertyMode::Edit) {
                collider.size = glm::vec2{std::max(size[0], 0.01f), std::max(size[1], 0.01f)};
            }
            widgets::TrackEdit(ctx.edit);
            break;
        }
        case ShapeType2D::Circle:
            DragFloatChecked("半径 radius", collider.radius, 0.5f, 0.01f, 0.0f, "%.1f", mode, ctx);
            break;
        case ShapeType2D::Capsule:
            DragFloatChecked("半径 radius", collider.radius, 0.5f, 0.01f, 0.0f, "%.1f", mode, ctx);
            DragFloatChecked("总高 height（含两端半球）", collider.height, 0.5f, 0.01f, 0.0f,
                             "%.1f", mode, ctx);
            widgets::HintText("圆心间距 = max(height - 2*radius, 0)");
            break;
        case ShapeType2D::Polygon: {
            int count = static_cast<int>(collider.vertexCount);
            if (widgets::DragIntRow("顶点数（3..8）", &count, 1, 3,
                                    static_cast<int>(Collider2D::kMaxPolygonVertices)) &&
                mode == PropertyMode::Edit && count != static_cast<int>(collider.vertexCount)) {
                GeneratePolygon(collider, static_cast<u8>(count));
            }
            widgets::TrackEdit(ctx.edit);
            const int shownCount =
                std::clamp<int>(static_cast<int>(collider.vertexCount), 0,
                                static_cast<int>(Collider2D::kMaxPolygonVertices));
            for (int i = 0; i < shownCount; ++i) {
                const std::string label = "顶点 " + std::to_string(i);
                float point[2] = {collider.vertices[i].x, collider.vertices[i].y};
                if (widgets::DragFloat2Row(label.c_str(), point, 1.0f, 0.0f, 0.0f, "%.1f") &&
                    mode == PropertyMode::Edit) {
                    collider.vertices[i] = glm::vec2{point[0], point[1]};
                }
                widgets::TrackEdit(ctx.edit);
            }
            break;
        }
    }

    float offset[2] = {collider.offset.x, collider.offset.y};
    if (widgets::DragFloat2Row("偏移 offset", offset, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        collider.offset = glm::vec2{offset[0], offset[1]};
    }
    widgets::TrackEdit(ctx.edit);

    float rotationDegrees = glm::degrees(collider.radians);
    if (widgets::DragFloatRow("旋转 (°)", &rotationDegrees, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        collider.radians = glm::radians(rotationDegrees);
    }
    widgets::TrackEdit(ctx.edit);

    DrawColliderFilterAndMaterial(collider.layer, collider.mask, collider.isTrigger,
                                  collider.density, collider.friction, collider.restitution,
                                  mode, ctx);

    const ShapeDesc2D primary = collider.ToShapeDesc2D();
    if (Collider2D::ValidateShape(primary)) {
        widgets::HintText("主形状几何: 合法");
    } else {
        ImGui::TextColored(ImVec4{1.0f, 0.55f, 0.35f, 1.0f},
                           "主形状几何非法（运行时将拒绝/回退）");
    }
    if (!collider.extraShapes.empty()) {
        ImGui::TextDisabled("额外形状 extraShapes: %zu 个（JSON 维护）",
                            collider.extraShapes.size());
    }
    widgets::HintText("形状轮廓实时显示于场景视图；与 CharacterController2D 互斥");
}

// ---- Collider3D ------------------------------------------------------------

int Shape3DIndex(ShapeType3D type) {
    switch (type) {
        case ShapeType3D::Box:
            return 0;
        case ShapeType3D::Sphere:
            return 1;
        case ShapeType3D::Capsule:
            return 2;
        case ShapeType3D::Cylinder:
            return 3;
        case ShapeType3D::Plane:
            return 4;
        case ShapeType3D::Mesh:
            return 5;
        case ShapeType3D::ConcaveMesh:
            return 6;
    }
    return 0;
}

void DrawCollider3D(Collider3D& collider, PropertyMode mode, PropertyDrawContext& ctx) {
    int shapeIndex = Shape3DIndex(collider.shape);
    const char* shapeItems[] = {"box（盒）", "sphere（球）", "capsule（胶囊）",
                                "cylinder（圆柱）", "plane（半空间平面）", "mesh（网格/凸包）",
                                "concave_mesh（静态凹网格）"};
    if (ImGui::Combo("形状 shape", &shapeIndex, shapeItems, 7) && mode == PropertyMode::Edit) {
        switch (shapeIndex) {
            case 0:
                collider.shape = ShapeType3D::Box;
                break;
            case 1:
                collider.shape = ShapeType3D::Sphere;
                break;
            case 2:
                collider.shape = ShapeType3D::Capsule;
                break;
            case 3:
                collider.shape = ShapeType3D::Cylinder;
                break;
            case 4:
                collider.shape = ShapeType3D::Plane;
                break;
            case 5:
                collider.shape = ShapeType3D::Mesh;
                break;
            case 6:
                collider.shape = ShapeType3D::ConcaveMesh;
                break;
        }
    }
    widgets::TrackEdit(ctx.edit);

    switch (collider.shape) {
        case ShapeType3D::Box: {
            float size[3] = {collider.size.x, collider.size.y, collider.size.z};
            if (widgets::DragFloat3Row("尺寸 size", size, 0.05f, 0.01f, 0.0f, "%.2f") &&
                mode == PropertyMode::Edit) {
                collider.size = glm::vec3{std::max(size[0], 0.01f), std::max(size[1], 0.01f),
                                          std::max(size[2], 0.01f)};
            }
            widgets::TrackEdit(ctx.edit);
            break;
        }
        case ShapeType3D::Sphere:
            DragFloatChecked("半径 radius", collider.radius, 0.02f, 0.01f, 0.0f, "%.3f", mode,
                             ctx);
            break;
        case ShapeType3D::Capsule:
        case ShapeType3D::Cylinder:
            DragFloatChecked("半径 radius", collider.radius, 0.02f, 0.01f, 0.0f, "%.3f", mode,
                             ctx);
            DragFloatChecked("总高 height（轴向 Y）", collider.height, 0.05f, 0.01f, 0.0f,
                             "%.3f", mode, ctx);
            if (collider.shape == ShapeType3D::Capsule) {
                widgets::HintText("胶囊圆心间距 = max(height - 2*radius, 0)");
            }
            break;
        case ShapeType3D::Plane: {
            float normal[3] = {collider.planeNormal.x, collider.planeNormal.y,
                               collider.planeNormal.z};
            if (widgets::DragFloat3Row("法线 planeNormal", normal, 0.05f, 0.0f, 0.0f, "%.3f") &&
                mode == PropertyMode::Edit) {
                collider.planeNormal = glm::vec3{normal[0], normal[1], normal[2]};
            }
            widgets::TrackEdit(ctx.edit);
            DragFloatChecked("偏移 planeDistance", collider.planeDistance, 0.05f, 0.0f, 0.0f,
                             "%.3f", mode, ctx);
            widgets::HintText("实心半空间 dot(normal, p) <= distance；仅兼容静态刚体");
            break;
        }
        case ShapeType3D::Mesh:
            ImGui::TextDisabled("网格数据: %zu 顶点 / %zu 三角形",
                                collider.meshVertices.size(), collider.meshIndices.size() / 3);
            widgets::HintText("顶点/索引由 JSON 维护；后端以凸包近似，仅静态/运动学");
            break;
        case ShapeType3D::ConcaveMesh:
            ImGui::TextDisabled("凹网格数据: %zu 顶点 / %zu 三角形",
                                collider.meshVertices.size(), collider.meshIndices.size() / 3);
            widgets::HintText("顶点/索引由 JSON 维护（三角形 CCW）；Jolt MeshShape，仅静态刚体");
            break;
    }

    float offset[3] = {collider.offset.x, collider.offset.y, collider.offset.z};
    if (widgets::DragFloat3Row("偏移 offset", offset, 0.05f, 0.0f, 0.0f, "%.3f") &&
        mode == PropertyMode::Edit) {
        collider.offset = glm::vec3{offset[0], offset[1], offset[2]};
    }
    widgets::TrackEdit(ctx.edit);

    float quaternion[4] = {collider.rotation.x, collider.rotation.y, collider.rotation.z,
                           collider.rotation.w};
    if (widgets::DragFloat4Row("旋转四元数 x/y/z/w", quaternion, 0.01f, 0.0f, 0.0f, "%.3f") &&
        mode == PropertyMode::Edit) {
        const glm::quat edited{quaternion[3], quaternion[0], quaternion[1], quaternion[2]};
        const float lengthSquared = glm::dot(edited, edited);
        if (lengthSquared > 1.0e-6f) {
            collider.rotation = glm::normalize(edited);
        }
    }
    widgets::TrackEdit(ctx.edit);

    DrawColliderFilterAndMaterial(collider.layer, collider.mask, collider.isTrigger,
                                  collider.density, collider.friction, collider.restitution,
                                  mode, ctx);

    const ShapeDesc3D desc = collider.ToShapeDesc3D();
    if (Collider3D::ValidateShape(desc)) {
        if (IsTriangleMeshShape(collider.shape) &&
            collider.meshIndices.size() % 3 != 0) {
            ImGui::TextColored(ImVec4{1.0f, 0.55f, 0.35f, 1.0f}, "mesh 索引数量须为 3 的倍数");
        } else {
            widgets::HintText("主形状几何: 合法");
        }
    } else {
        ImGui::TextColored(ImVec4{1.0f, 0.55f, 0.35f, 1.0f},
                           "主形状几何非法（运行时将拒绝/回退）");
    }
    widgets::HintText("形状轮廓实时显示于 3D 场景视图；与 CharacterController3D 互斥");
}

// ---- CharacterController2D / 3D --------------------------------------------

void DrawCharacterController2D(CharacterController2D& controller, PropertyMode mode,
                               PropertyDrawContext& ctx) {
    DragFloatChecked("半径 radius", controller.radius, 0.5f, 0.01f, 0.0f, "%.1f", mode, ctx);
    DragFloatChecked("总高 height", controller.height, 0.5f, 0.01f, 0.0f, "%.1f", mode, ctx);
    DragFloatChecked("移动速度 moveSpeed", controller.moveSpeed, 5.0f, 0.0f, 0.0f, "%.1f", mode,
                     ctx);
    DragFloatChecked("跳跃高度 jumpHeight", controller.jumpHeight, 2.0f, 0.0f, 0.0f, "%.1f",
                     mode, ctx);
    DragFloatChecked("最大坡角 maxSlopeAngle (°)", controller.maxSlopeAngle, 0.5f, 0.0f, 89.0f,
                     "%.1f", mode, ctx);
    DragFloatChecked("台阶高度 stepHeight", controller.stepHeight, 0.5f, 0.0f, 0.0f, "%.1f",
                     mode, ctx);
    DragFloatChecked("穿透容差 skinWidth", controller.skinWidth, 0.1f, 0.01f, 0.0f, "%.2f",
                     mode, ctx);
    DragFloatChecked("土狼时间 coyoteTime", controller.coyoteTime, 0.01f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("空中控制 airControl", controller.airControl, 0.01f, 0.0f, 1.0f, "%.3f",
                     mode, ctx);
    DrawHexU32("layer（十六进制）", controller.layer, mode, ctx);
    DrawHexU32("mask（十六进制）", controller.mask, mode, ctx);

    const float halfSegment = std::max(controller.height * 0.5f - controller.radius, 0.0f);
    ImGui::TextDisabled("胶囊半段=%.1f px | 参数: %s", halfSegment,
                        controller.ValidateParams() ? "合法" : "非法");
    ImGui::TextDisabled("运行时: 着地=%d 陡坡=%d 接触=%d 土狼=%.2f",
                        controller.IsGrounded() ? 1 : 0, controller.IsOnSteepSlope() ? 1 : 0,
                        controller.HasGroundContact() ? 1 : 0, controller.CoyoteTimer());
    const glm::vec2 velocity = controller.LinearVelocity();
    ImGui::TextDisabled("速度: (%.1f, %.1f) px/s", velocity.x, velocity.y);
    const CharacterController2D::ProbeDebug& ground = controller.GroundProbe();
    const CharacterController2D::ProbeDebug& step = controller.StepProbe();
    ImGui::TextDisabled("探测: 地面 %s%s | 台阶 %s%s", ground.active ? "开" : "关",
                        ground.hit ? "(命中)" : "", step.active ? "开" : "关",
                        step.hit ? "(命中)" : "");
    widgets::HintText("选中时场景视图显示胶囊轮廓/地面探测/台阶容差/坡度容差线框");
    widgets::HintText("与 Rigidbody2D/Collider2D 互斥；参数编辑实时预览");
}

void DrawCharacterController3D(CharacterController3D& controller, PropertyMode mode,
                               PropertyDrawContext& ctx) {
    // height >= 2*radius：用动态上下限保证任何编辑结果仍合法（避免 FromJson 回退默认）。
    const float radiusMax = controller.height > 0.0f ? controller.height * 0.5f : 0.9f;
    DragFloatChecked("半径 radius", controller.radius, 0.01f, 0.001f, std::max(radiusMax, 0.001f),
                     "%.3f", mode, ctx);
    const float heightMin = std::max(2.0f * controller.radius, 0.002f);
    {
        float edited = controller.height;
        const bool changed =
            widgets::DragFloatRow("总高 height（须 >= 2*radius）", &edited, 0.05f, heightMin, 0.0f,
                                  "%.3f") &&
            mode == PropertyMode::Edit;
        if (changed) {
            controller.height = std::max(edited, 2.0f * controller.radius);
        }
        widgets::TrackEdit(ctx.edit);
    }
    DragFloatChecked("移动速度 moveSpeed", controller.moveSpeed, 0.1f, 0.0f, 0.0f, "%.2f", mode,
                     ctx);
    DragFloatChecked("跳跃高度 jumpHeight", controller.jumpHeight, 0.05f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("最大坡角 slopeLimit (°)", controller.slopeLimit, 0.5f, 0.0f, 89.0f,
                     "%.1f", mode, ctx);
    DragFloatChecked("台阶高度 stepHeight", controller.stepHeight, 0.02f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("穿透容差 skinWidth", controller.skinWidth, 0.002f, 0.001f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("土狼时间 coyoteTime", controller.coyoteTime, 0.01f, 0.0f, 0.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("空中控制 airControl", controller.airControl, 0.01f, 0.0f, 1.0f, "%.3f",
                     mode, ctx);
    DragFloatChecked("质量 mass", controller.mass, 1.0f, 0.01f, 0.0f, "%.1f", mode, ctx);
    DragFloatChecked("摩擦 friction", controller.friction, 0.01f, 0.0f, 0.0f, "%.3f", mode,
                     ctx);
    bool sticking = controller.enhancedSticking;
    if (ImGui::Checkbox("增强贴地 enhancedSticking", &sticking) &&
        mode == PropertyMode::Edit) {
        controller.enhancedSticking = sticking;
    }
    widgets::TrackEdit(ctx.edit);
    DrawHexU32("layer（十六进制）", controller.layer, mode, ctx);
    DrawHexU32("mask（十六进制）", controller.mask, mode, ctx);

    const float halfSegment = std::max(controller.height * 0.5f - controller.radius, 0.0f);
    ImGui::TextDisabled("胶囊半段=%.3f m | 参数: %s", halfSegment,
                        controller.ValidateParams() ? "合法" : "非法");
    ImGui::TextDisabled("运行时: 着地=%d 陡坡=%d 接触=%d 土狼=%.2f",
                        controller.IsGrounded() ? 1 : 0, controller.IsOnSteepSlope() ? 1 : 0,
                        controller.HasGroundContact() ? 1 : 0, controller.CoyoteTimer());
    const glm::vec3 velocity = controller.LinearVelocity();
    ImGui::TextDisabled("速度: (%.2f, %.2f, %.2f) m/s", velocity.x, velocity.y, velocity.z);
    const CharacterController3D::ProbeDebug& ground = controller.GroundProbe();
    const CharacterController3D::ProbeDebug& step = controller.StepProbe();
    ImGui::TextDisabled("探测: 地面 %s%s | 台阶 %s%s", ground.active ? "开" : "关",
                        ground.hit ? "(命中)" : "", step.active ? "开" : "关",
                        step.hit ? "(命中)" : "");
    widgets::HintText("选中时场景视图显示胶囊轮廓/地面探测/台阶容差/坡度容差线框");
    widgets::HintText("与 Rigidbody3D/Collider3D 互斥；参数编辑实时预览");
}

// ---- PlatformMover2D / 3D --------------------------------------------------

void DrawPlatformMover2D(PlatformMover2D& mover, PropertyMode mode, PropertyDrawContext& ctx) {
    float axis[2] = {mover.axis.x, mover.axis.y};
    if (widgets::DragFloat2Row("方向 axis", axis, 0.05f, 0.0f, 0.0f, "%.3f") &&
        mode == PropertyMode::Edit) {
        mover.axis = glm::vec2{axis[0], axis[1]};
    }
    widgets::TrackEdit(ctx.edit);
    DragFloatChecked("单程距离 distance", mover.distance, 2.0f, 0.01f, 0.0f, "%.1f", mode, ctx);
    DragFloatChecked("单程速度 speed", mover.speed, 2.0f, 0.01f, 0.0f, "%.1f", mode, ctx);
    const bool axisValid = glm::length(mover.axis) > 1.0e-6f;
    widgets::HintText(axisValid ? "三角波往返：起点 ↔ 起点 + axis * distance；仅播放态驱动"
                                : "axis 为零向量，播放时不会移动");
    widgets::HintText("建议搭配 kinematic Rigidbody2D + 静态 Collider2D");
}

void DrawPlatformMover3D(PlatformMover3D& mover, PropertyMode mode, PropertyDrawContext& ctx) {
    float axis[3] = {mover.axis.x, mover.axis.y, mover.axis.z};
    if (widgets::DragFloat3Row("平移方向 axis", axis, 0.05f, 0.0f, 0.0f, "%.3f") &&
        mode == PropertyMode::Edit) {
        mover.axis = glm::vec3{axis[0], axis[1], axis[2]};
    }
    widgets::TrackEdit(ctx.edit);
    DragFloatChecked("单程距离 distance", mover.distance, 0.05f, 0.01f, 0.0f, "%.3f", mode, ctx);
    DragFloatChecked("单程速度 speed", mover.speed, 0.05f, 0.01f, 0.0f, "%.3f", mode, ctx);
    float rotationAxis[3] = {mover.rotationAxis.x, mover.rotationAxis.y, mover.rotationAxis.z};
    if (widgets::DragFloat3Row("自转轴 rotationAxis", rotationAxis, 0.05f, 0.0f, 0.0f, "%.3f") &&
        mode == PropertyMode::Edit) {
        mover.rotationAxis = glm::vec3{rotationAxis[0], rotationAxis[1], rotationAxis[2]};
    }
    widgets::TrackEdit(ctx.edit);
    DragFloatChecked("自转角速度 (°/秒)", mover.rotationSpeed, 5.0f, 0.0f, 0.0f, "%.1f", mode,
                     ctx);
    const bool axisValid = glm::length(mover.axis) > 1.0e-6f;
    const bool spinValid = glm::length(mover.rotationAxis) > 1.0e-6f;
    widgets::HintText(axisValid ? "三角波往返：起点 ↔ 起点 + axis * distance"
                                : "axis 为零向量，播放时不会平移");
    widgets::HintText(spinValid ? "自转按 rotationSpeed 度/秒（0 = 不自转）"
                                : "rotationAxis 为零向量，播放时不会自转");
    widgets::HintText("建议搭配 kinematic Rigidbody3D + 静态 Collider3D");
}

} // namespace

void RegisterPhysicsDrawers() {
    PropertyRegistry& registry = PropertyRegistry::Get();

    const std::string rb2d{Rigidbody2D{}.TypeName()};
    const std::string col2d{Collider2D{}.TypeName()};
    const std::string char2d{CharacterController2D{}.TypeName()};
    const std::string mover2d{PlatformMover2D{}.TypeName()};
    const std::string rb3d{Rigidbody3D{}.TypeName()};
    const std::string col3d{Collider3D{}.TypeName()};
    const std::string char3d{CharacterController3D{}.TypeName()};
    const std::string mover3d{PlatformMover3D{}.TypeName()};

    registry.RegisterDrawer<Rigidbody2D>(rb2d, &DrawRigidbody2D);
    registry.RegisterDrawer<Collider2D>(col2d, &DrawCollider2D);
    registry.RegisterDrawer<CharacterController2D>(char2d, &DrawCharacterController2D);
    registry.RegisterDrawer<PlatformMover2D>(mover2d, &DrawPlatformMover2D);
    registry.RegisterDrawer<Rigidbody3D>(rb3d, &DrawRigidbody3D);
    registry.RegisterDrawer<Collider3D>(col3d, &DrawCollider3D);
    registry.RegisterDrawer<CharacterController3D>(char3d, &DrawCharacterController3D);
    registry.RegisterDrawer<PlatformMover3D>(mover3d, &DrawPlatformMover3D);

    registry.RegisterRemove<Rigidbody2D>(rb2d);
    registry.RegisterRemove<Collider2D>(col2d);
    registry.RegisterRemove<CharacterController2D>(char2d);
    registry.RegisterRemove<PlatformMover2D>(mover2d);
    registry.RegisterRemove<Rigidbody3D>(rb3d);
    registry.RegisterRemove<Collider3D>(col3d);
    registry.RegisterRemove<CharacterController3D>(char3d);
    registry.RegisterRemove<PlatformMover3D>(mover3d);
}

} // namespace gs::editor
