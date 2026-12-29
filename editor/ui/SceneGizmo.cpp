#include "editor/ui/SceneGizmo.h"

#include <cmath>
#include <cstring>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "imgui.h"
#include "ImGuizmo.h"

#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/Terrain/Terrain.h"
#include "framework/Transform.h"

namespace gs::editor {
namespace {

ImGuizmo::OPERATION ToImGuizmoOperation(SceneGizmo::Operation operation, bool twoD) {
    switch (operation) {
        case SceneGizmo::Operation::Translate:
            return twoD ? static_cast<ImGuizmo::OPERATION>(ImGuizmo::TRANSLATE_X | ImGuizmo::TRANSLATE_Y)
                        : ImGuizmo::TRANSLATE;
        case SceneGizmo::Operation::Rotate:
            return twoD ? ImGuizmo::ROTATE_SCREEN : ImGuizmo::ROTATE;
        case SceneGizmo::Operation::Scale:
            return twoD ? static_cast<ImGuizmo::OPERATION>(ImGuizmo::SCALE_X | ImGuizmo::SCALE_Y)
                        : ImGuizmo::SCALE;
    }
    return ImGuizmo::TRANSLATE;
}

const char* CommandName(SceneGizmo::Operation operation) {
    switch (operation) {
        case SceneGizmo::Operation::Translate:
            return "移动实体";
        case SceneGizmo::Operation::Rotate:
            return "旋转实体";
        case SceneGizmo::Operation::Scale:
            return "缩放实体";
    }
    return "变换实体";
}

// Manipulate 改写后的世界矩阵 → 实体局部 Transform。
// 世界矩阵 = parentWorld × local；先左乘 parentWorld 逆得到局部矩阵，再分解为
// T / R(quat) / S。不走 DecomposeMatrixToComponents：那套角度顺序与项目 YXZ 约定
// 不一致，且官方注明数值不稳定。
void ApplyWorldMatrix(gs::Transform& transform, const glm::mat4& world, bool twoD,
                      const TransformValues& before) {
    glm::mat4 local = world;
    if (gs::Transform* parent = transform.GetParent(); parent != nullptr) {
        local = glm::inverse(parent->WorldMatrix()) * world;
    }
    glm::vec3 translation{local[3]};
    glm::vec3 basisX{local[0]};
    glm::vec3 basisY{local[1]};
    glm::vec3 basisZ{local[2]};
    float sx = glm::length(basisX);
    float sy = glm::length(basisY);
    float sz = glm::length(basisZ);
    // 退化（列长为 0）或非有限值：沿用拖动前缩放，避免把 NaN 写进场景。
    const auto safeScale = [](float value, float fallback) {
        return (std::isfinite(value) && value > 1.0e-5f) ? value : fallback;
    };
    sx = safeScale(sx, before.scale.x);
    sy = safeScale(sy, before.scale.y);
    sz = safeScale(sz, before.scale.z);
    glm::mat3 rotation{basisX / sx, basisY / sy, basisZ / sz};
    // 负缩放（镜像）：glm::length 恒为正，用行列式符号把符号还给 X 轴。
    if (glm::determinant(rotation) < 0.0f) {
        sx = -sx;
        rotation[0] = -rotation[0];
    }
    glm::quat quat = glm::normalize(glm::quat_cast(rotation));
    if (twoD) {
        // 2D：只保留绕 Z 的旋转（剔除 x/y 数值噪声，纯 Z 旋转才能继续走 "rot" 存档）；
        // Z 位置与 Z 缩放沿用拖动前的值（2D 手柄不提供 Z 轴）。
        const float angle = 2.0f * std::atan2(quat.z, quat.w);
        quat = glm::quat{std::cos(angle * 0.5f), 0.0f, 0.0f, std::sin(angle * 0.5f)};
        translation.z = before.position.z;
        sz = before.scale.z;
    }
    transform.SetLocalPosition(translation);
    transform.SetLocalRotation(quat);
    transform.SetLocalScale(glm::vec3{sx, sy, sz});
}

} // namespace

void SceneGizmo::Build2DMatrices(const glm::vec2& center, float zoom, int width, int height,
                                 glm::mat4& outView, glm::mat4& outProjection) {
    outView = glm::mat4{1.0f};
    const float safeZoom = zoom > 1.0e-4f ? zoom : 1.0f;
    const float halfW = static_cast<float>(width) * 0.5f / safeZoom;
    const float halfH = static_cast<float>(height) * 0.5f / safeZoom;
    // 世界 y 向下：屏幕顶部（center.y - halfH）要落到 NDC +1，所以 ortho 的 top 参数
    // 传 center.y - halfH、bottom 传 center.y + halfH；z 用 ±1000 覆盖 2D 实体的 z 偏移。
    outProjection = glm::ortho(center.x - halfW, center.x + halfW, center.y + halfH,
                               center.y - halfH, -1000.0f, 1000.0f);
}

void SceneGizmo::CancelDrag(gs::Scene* scene) noexcept {
    if (m_Dragging && m_DragTerrain && scene != nullptr) {
        if (gs::Entity* entity = scene->Find(m_DragEntity)) {
            if (gs::Terrain* terrain = entity->Get<gs::Terrain>()) {
                terrain->gridOffset = m_DragTerrainBeforeOffset;
            }
            entity->transform.SetLocalPosition(
                gs::TerrainPositionFromOffset(m_DragTerrainBeforeOffset));
            entity->transform.SetLocalRotation(glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
            entity->transform.SetLocalScale(glm::vec3{1.0f, 1.0f, 1.0f});
        }
    }
    m_Dragging = false;
    m_DragEntity = EntityId{};
    m_DragTerrain = false;
}

SceneGizmo::Result SceneGizmo::Update(gs::Entity* entity, bool editable, const Frame& frame) {
    Result result;
    if (!editable || entity == nullptr || frame.rectSize.x < 8.0f || frame.rectSize.y < 8.0f) {
        // 播放/取消选中/目标被删：放弃未完成的拖动，不提交撤销。
        if (m_Dragging && m_DragTerrain && entity != nullptr && entity->id == m_DragEntity) {
            if (gs::Terrain* terrain = entity->Get<gs::Terrain>()) {
                terrain->gridOffset = m_DragTerrainBeforeOffset;
            }
            entity->transform.SetLocalPosition(
                gs::TerrainPositionFromOffset(m_DragTerrainBeforeOffset));
            entity->transform.SetLocalRotation(glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
            entity->transform.SetLocalScale(glm::vec3{1.0f, 1.0f, 1.0f});
        }
        m_Dragging = false;
        m_DragEntity = EntityId{};
        m_DragTerrain = false;
        return result;
    }
    if (m_Dragging && entity->id != m_DragEntity) {
        // 拖动中途换了选中目标：按中断处理（ImGuizmo 的 editingID 也会自然失配）。
        m_Dragging = false;
        m_DragTerrain = false;
    }
    const bool terrainMode =
        frame.terrainTranslateOnly && entity->Get<gs::Terrain>() != nullptr;
    if (!m_Dragging) {
        // 每帧空闲时刷新 before 快照：按下把手的第一帧 Manipulate 就会改写矩阵，
        // 所以 before 必须取"上一帧/本帧调用前"的原始局部值。
        m_Before = TransformValues::Capture(entity->transform);
        if (terrainMode) {
            m_DragTerrainBeforeOffset = entity->Get<gs::Terrain>()->gridOffset;
        }
    }

    glm::mat4 world = entity->transform.WorldMatrix();
    float matrix[16];
    std::memcpy(matrix, &world[0][0], sizeof(matrix));
    float delta[16];
    std::memset(delta, 0, sizeof(delta));

    const ImGuizmo::OPERATION operation =
        terrainMode
            ? (frame.twoD
                   ? static_cast<ImGuizmo::OPERATION>(ImGuizmo::TRANSLATE_X | ImGuizmo::TRANSLATE_Y)
                   : ImGuizmo::TRANSLATE)
            : ToImGuizmoOperation(m_Operation, frame.twoD);
    const ImGuizmo::MODE mode =
        (terrainMode || !m_LocalSpace) ? ImGuizmo::WORLD : ImGuizmo::LOCAL;

    float snapTranslation[3] = {0.0f, 0.0f, 0.0f};
    float snapScalar = 0.0f;
    const float* snap = nullptr;
    if (frame.snapEnabled || terrainMode) {
        switch (terrainMode ? Operation::Translate : m_Operation) {
            case Operation::Translate: {
                const float step = terrainMode ? 16.0f : (frame.twoD ? 16.0f : 0.25f);
                snapTranslation[0] = snapTranslation[1] = snapTranslation[2] = step;
                snap = snapTranslation;
                break;
            }
            case Operation::Rotate:
                snapScalar = 15.0f;
                snap = &snapScalar;
                break;
            case Operation::Scale:
                snapScalar = 0.1f;
                snap = &snapScalar;
                break;
        }
    }

    ImGuizmo::SetDrawlist(ImGui::GetWindowDrawList());
    ImGuizmo::SetRect(frame.rectMin.x, frame.rectMin.y, frame.rectSize.x, frame.rectSize.y);
    ImGuizmo::SetOrthographic(frame.orthographic);
    // 2D：平移/缩放隐藏 Z 轴（参数 true = 隐藏）；但旋转用的是 ROTATE_SCREEN（屏幕空间外环），
    // ImGuizmo 只在 mAxisMask == 0 时绘制这个外环，所以 2D 旋转不能掩码 Z。
    // 且 2D 不做轴翻转（正交俯视下 Y 轴始终朝世界 +Y）。
    // R2-H：地形平移只保留 XZ 平面轴（3D 视图隐藏 Y 轴）。
    const bool maskY = terrainMode && !frame.twoD;
    const bool maskZ = frame.twoD && (terrainMode || m_Operation != Operation::Rotate);
    ImGuizmo::SetAxisMask(false, maskY, maskZ);
    ImGuizmo::AllowAxisFlip(!frame.twoD);
    // 按住 Alt（相机环绕/平移修饰键）时只画不响应，把鼠标让给相机。
    ImGuizmo::Enable(frame.allowInput);

    ImGuizmo::PushID("gs-scene-gizmo");
    const bool changed = ImGuizmo::Manipulate(&frame.view[0][0], &frame.projection[0][0], operation,
                                              mode, matrix, delta, snap, nullptr, nullptr);
    const bool usingNow = ImGuizmo::IsUsing();
    const bool overHandle =
        ImGuizmo::IsOver() || ImGuizmo::GetHoveredHandleType() != ImGuizmo::MT_NONE;
    ImGuizmo::PopID();
    ImGuizmo::Enable(true); // 复位全局开关，别把"禁用"漏给其他使用方

    if (usingNow && !m_Dragging) {
        m_Dragging = true;
        m_DragEntity = entity->id;
        m_DragCommand = terrainMode ? "移动地形" : CommandName(m_Operation);
        m_DragTerrain = terrainMode;
    }
    if (m_Dragging && changed) {
        if (terrainMode) {
            // R2-H：世界平移吸附 16 m 网格 → gridOffset；Transform 位置/旋转/缩放同步锁定。
            const CellCoord offset = gs::TerrainOffsetFromPosition(
                glm::vec3{matrix[12], matrix[13], matrix[14]});
            if (gs::Terrain* terrain = entity->Get<gs::Terrain>()) {
                terrain->gridOffset = offset;
            }
            const glm::vec3 targetWorld = gs::TerrainPositionFromOffset(offset);
            glm::vec3 localPos = targetWorld;
            if (gs::Transform* parent = entity->transform.GetParent(); parent != nullptr) {
                const glm::vec4 local =
                    glm::inverse(parent->WorldMatrix()) * glm::vec4{targetWorld, 1.0f};
                localPos = glm::vec3{local.x, local.y, local.z};
            }
            entity->transform.SetLocalPosition(localPos);
            entity->transform.SetLocalRotation(glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
            entity->transform.SetLocalScale(glm::vec3{1.0f, 1.0f, 1.0f});
        } else {
            glm::mat4 modified;
            std::memcpy(&modified[0][0], matrix, sizeof(matrix));
            ApplyWorldMatrix(entity->transform, modified, frame.twoD, m_Before);
        }
    }

    result.hovered = overHandle || usingNow;
    result.usingNow = usingNow;
    if (m_Dragging && !usingNow) {
        const bool wasTerrain = m_DragTerrain;
        m_Dragging = false;
        m_DragEntity = EntityId{};
        m_DragTerrain = false;
        if (terrainMode || wasTerrain) {
            const gs::Terrain* terrain = entity->Get<gs::Terrain>();
            const CellCoord afterOffset =
                terrain != nullptr ? terrain->gridOffset : m_DragTerrainBeforeOffset;
            if (afterOffset != m_DragTerrainBeforeOffset) {
                result.dragEnded = true;
                result.entity = entity->id;
                result.terrainMove = true;
                result.beforeOffset = m_DragTerrainBeforeOffset;
                result.afterOffset = afterOffset;
                result.before = m_Before;
                result.after = TransformValues::Capture(entity->transform);
                result.commandName = "移动地形";
            }
        } else {
            const TransformValues after = TransformValues::Capture(entity->transform);
            if (after != m_Before) {
                result.dragEnded = true;
                result.entity = entity->id;
                result.before = m_Before;
                result.after = after;
                result.commandName = m_DragCommand;
            }
        }
    }
    return result;
}

} // namespace gs::editor
