#pragma once

// 场景视图拾取收口（M8.3 §8.3.5；M8.4 §8.4.2 确认为唯一编辑态拾取入口）。
//
// 统一链路：UI（PickUIEntity）优先 → 3D 屏幕射线 vs 网格实体 OBB（仅 3D 视图）
// → 2D 精灵 OBB（仅 2D 视图）。规则只在这里写一次，SceneViewPanel 只调用
// PickEntityAt，不自行加分支判断。
//
// 与播放态路由的关系（M8.4 §8.4.2）：本函数只服务编辑态拾取（SceneViewPanel 仅在
// ctx.IsEditable() 即非播放态调用）；播放态鼠标事件走 EditorLayer::OnEvent 的同一条优先级
// 链「ImGui 模态/弹窗 → UISystem::HandleEvent（UI 优先吞事件）→ 世界/玩法层」，UISystem
// 返回 true 即截断，不再下发；两条路径都以 UI 优先且互斥（播放态不跑本函数），不会双重消费。
//
// 3D 拾取口径：单位立方体 [-0.5, 0.5]^3 经 model = WorldMatrix × Scale(size) 变换
// （与 Scene::CollectDrawables 的 MeshDrawItem.model 同口径），把射线用 model 的逆
// 变到实体局部空间做 slab 检测；invModel 是线性变换，局部射线参数 t 与世界射线参数
// 相同，因此不同实体可直接比较 t 取最近命中。旋转 45°/非均匀缩放的实体也贴合。
//
// 2D 拾取口径（M3 既有）：精灵世界 OBB（中心 = WorldPosition，旋转 = WorldRotation，
// 尺寸 = 基准尺寸 × WorldScale），取 layer 最大者；同 layer 取创建序靠后（后画者优先）。
//
// 本头文件只含内联函数：SceneViewPanel 与无头探针共用同一份实现，避免测试复制口径。

#include <algorithm>
#include <cmath>
#include <limits>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Camera.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/gui/GuiRender.h"
#include "render/Camera2D.h"
#include "render/Camera3D.h"
#include "render/Model.h"
#include "render/Texture.h"

namespace gs::editor {

// 世界空间 OBB：与 Scene::MakeSprite 完全同口径——
//   中心 = WorldPosition，旋转 = WorldRotation，尺寸 = SpriteRenderer::BaseSize() × WorldScale。
// 选中框与拾取都按它算，才能和画面上旋转后的精灵对齐。
struct WorldObb {
    glm::vec2 center{0.0f, 0.0f};
    glm::vec2 half{0.0f, 0.0f}; // 局部半宽半高（已乘世界缩放），旋转前
    float rotation = 0.0f;      // 弧度，与 SpriteBatch 的旋转矩阵同号
};

inline WorldObb ComputeSpriteWorldObb(gs::Entity& entity, const gs::SpriteRenderer& sprite) {
    WorldObb obb;
    obb.center = entity.transform.WorldPosition();
    obb.half = glm::abs(sprite.BaseSize() * entity.transform.WorldScale()) * 0.5f;
    obb.rotation = entity.transform.WorldRotation();
    return obb;
}

inline bool ObbContains(const WorldObb& obb, const glm::vec2& worldPos) {
    const glm::vec2 delta = worldPos - obb.center;
    const float c = std::cos(obb.rotation);
    const float s = std::sin(obb.rotation);
    // 把点转回 OBB 局部坐标（R(-θ)）再按半宽半高判断。
    const float lx = delta.x * c + delta.y * s;
    const float ly = -delta.x * s + delta.y * c;
    return std::abs(lx) <= obb.half.x && std::abs(ly) <= obb.half.y;
}

// 2D 拾取：worldPos 落在哪些带 SpriteRenderer 的实体旋转包围盒内 → 取 layer 最大的；
// layer 相同取创建序（Entity::order）更大的（近似"后画者优先"，与层级树顺序口径一致）。
// M16.4 世界流送内部实体（cell 根 / 地形 patch）：不作为普通可选中对象参与拾取。
inline bool IsWorldInternalEntity(const gs::Entity& entity) {
    return entity.tag == "world_cell" || entity.tag == "terrain_chunk" ||
           entity.tag == "world_terrain";
}

inline gs::Entity* PickSpriteEntity2D(gs::Scene& scene, const glm::vec2& worldPos) {
    gs::Entity* best = nullptr;
    int bestLayer = -1;
    u64 bestOrder = 0;
    scene.ForEachEntity([&](gs::Entity& entity) {
        if (IsWorldInternalEntity(entity)) {
            return;
        }
        const auto* sprite = entity.Get<gs::SpriteRenderer>();
        if (sprite == nullptr) {
            return;
        }
        const WorldObb box = ComputeSpriteWorldObb(entity, *sprite);
        if (!ObbContains(box, worldPos)) {
            return;
        }
        const int layer = std::clamp(sprite->layer, 0, 255);
        if (best == nullptr || layer > bestLayer ||
            (layer == bestLayer && entity.order >= bestOrder)) {
            best = &entity;
            bestLayer = layer;
            bestOrder = entity.order;
        }
    });
    return best;
}

// 射线 vs 轴对齐盒 [boxMin, boxMax]（slab 法）。outT 为射线参数（起点在盒内取 0）。
inline bool RaySlabBox(const glm::vec3& origin, const glm::vec3& dir, const glm::vec3& boxMin,
                       const glm::vec3& boxMax, float& outT) {
    float tMin = -std::numeric_limits<float>::infinity();
    float tMax = std::numeric_limits<float>::infinity();
    for (int axis = 0; axis < 3; ++axis) {
        const float o = origin[axis];
        const float d = dir[axis];
        if (std::abs(d) < 1.0e-8f) {
            if (o < boxMin[axis] || o > boxMax[axis]) {
                return false; // 射线与该轴对称面平行且在盒外
            }
            continue;
        }
        float t1 = (boxMin[axis] - o) / d;
        float t2 = (boxMax[axis] - o) / d;
        if (t1 > t2) {
            std::swap(t1, t2);
        }
        tMin = std::max(tMin, t1);
        tMax = std::min(tMax, t2);
        if (tMin > tMax) {
            return false;
        }
    }
    if (tMax < 0.0f) {
        return false; // 盒在射线身后
    }
    outT = tMin >= 0.0f ? tMin : 0.0f; // 起点在盒内：按最近距离 0 处理
    return true;
}

// 射线 vs 单位立方体 [-0.5, 0.5]^3（图元 MeshRenderer 的局部包围盒）。
inline bool RaySlabUnitCube(const glm::vec3& origin, const glm::vec3& dir, float& outT) {
    return RaySlabBox(origin, dir, glm::vec3{-0.5f}, glm::vec3{0.5f}, outT);
}

// 3D 视图点击拾取：FBO 像素（左上原点、y 向下）→ 世界射线 → 最近命中的 MeshRenderer 实体。
// 反投影用 Camera3D 的 GL 约定 ViewProjection（不含 VK 修正矩阵）：NDC y = +1 是画面顶部，
// 对应像素 y 越小 → ndcY = 1 - 2 * (py / height)。
inline bool MakeCameraRay(const gs::Camera3D& camera, const glm::vec2& pixel,
                          const gs::Extent2D& fbSize, glm::vec3& outOrigin, glm::vec3& outDir) {
    if (fbSize.width <= 0 || fbSize.height <= 0) {
        return false;
    }
    const float ndcX = (pixel.x / static_cast<float>(fbSize.width)) * 2.0f - 1.0f;
    const float ndcY = 1.0f - (pixel.y / static_cast<float>(fbSize.height)) * 2.0f;
    const glm::mat4 inverseVp = glm::inverse(camera.GetViewProjection());
    glm::vec4 nearPoint = inverseVp * glm::vec4{ndcX, ndcY, -1.0f, 1.0f};
    glm::vec4 farPoint = inverseVp * glm::vec4{ndcX, ndcY, 1.0f, 1.0f};
    if (std::abs(nearPoint.w) < 1.0e-8f || std::abs(farPoint.w) < 1.0e-8f) {
        return false;
    }
    nearPoint /= nearPoint.w;
    farPoint /= farPoint.w;
    outOrigin = glm::vec3{nearPoint.x, nearPoint.y, nearPoint.z};
    const glm::vec3 delta{farPoint.x - nearPoint.x, farPoint.y - nearPoint.y,
                          farPoint.z - nearPoint.z};
    const float len = glm::length(delta);
    if (!(len > 1.0e-8f)) {
        return false;
    }
    outDir = delta / len;
    return true;
}

inline gs::Entity* PickMeshEntity3D(gs::Scene& scene, const gs::Camera3D& camera,
                                    const glm::vec2& pixel, const gs::Extent2D& fbSize) {
    glm::vec3 origin{};
    glm::vec3 direction{};
    if (!MakeCameraRay(camera, pixel, fbSize, origin, direction)) {
        return nullptr;
    }

    gs::Entity* best = nullptr;
    float bestT = std::numeric_limits<float>::max();
    scene.ForEachEntity([&](gs::Entity& entity) {
        if (IsWorldInternalEntity(entity)) {
            return;
        }
        const auto* mesh = entity.Get<gs::MeshRenderer>();
        if (mesh == nullptr) {
            return;
        }
        // 模型实体（M10）：局部包围盒 = 模型空间 AABB（已烘焙节点变换）；图元仍是单位立方体。
        // 模型尚未回填/加载失败时 Scene 不绘制它，这里也不参与拾取。
        glm::vec3 localMin{-0.5f};
        glm::vec3 localMax{0.5f};
        if (!mesh->modelPath.empty()) {
            if (mesh->model == nullptr || !mesh->model->IsValid()) {
                return;
            }
            localMin = mesh->model->BoundsMin();
            localMax = mesh->model->BoundsMax();
        }
        const glm::mat4 model = mesh->ModelMatrix(entity.transform.WorldMatrix());
        const glm::mat4 inverseModel = glm::inverse(model);
        const glm::vec4 localOrigin = inverseModel * glm::vec4{origin, 1.0f};
        const glm::vec4 localDirection = inverseModel * glm::vec4{direction, 0.0f};
        float tHit = 0.0f;
        if (!RaySlabBox(glm::vec3{localOrigin.x, localOrigin.y, localOrigin.z},
                        glm::vec3{localDirection.x, localDirection.y, localDirection.z}, localMin,
                        localMax, tHit)) {
            return;
        }
        if (tHit < bestT) {
            bestT = tHit;
            best = &entity;
        }
    });
    return best;
}

// 场景相机图标拾取（Unity 风格 Gizmos）：Camera 实体在场景视图画成图标（选中时加视锥），
// 点击图标即选中相机（优先于场景网格/精灵，与 Unity 的 gizmo 图标一致）。图标中心：
//   3D 视图 = 相机世界位置经场景相机投影到 FBO 像素；
//   2D 视图 = Camera2D::WorldToScreen（FBO 像素）。
// 命中半径按 FBO 像素（约 18px）；多台相机取最近，并列取创建序靠后。
inline gs::Entity* PickCameraEntity(gs::Scene& scene, const glm::vec2& mouseFb, bool view3D,
                                    const gs::Camera2D& camera2D, const gs::Camera3D& camera3D,
                                    const gs::Extent2D& fbSize) {
    if (fbSize.width <= 0 || fbSize.height <= 0) {
        return nullptr;
    }
    constexpr float kIconPickRadiusPx = 18.0f;
    const float radiusSq = kIconPickRadiusPx * kIconPickRadiusPx;
    const glm::mat4 viewProjection = view3D ? camera3D.GetViewProjection() : glm::mat4{1.0f};
    gs::Entity* best = nullptr;
    float bestDistSq = radiusSq;
    u64 bestOrder = 0;
    scene.ForEachEntity([&](gs::Entity& entity) {
        if (entity.Get<gs::Camera>() == nullptr) {
            return;
        }
        glm::vec2 center{0.0f, 0.0f};
        if (view3D) {
            const glm::vec3 world = entity.transform.WorldPosition3D();
            const glm::vec4 clip = viewProjection * glm::vec4{world, 1.0f};
            if (clip.w <= 1.0e-4f) {
                return; // 相机在场景相机背后
            }
            center = glm::vec2{(clip.x / clip.w * 0.5f + 0.5f) * static_cast<float>(fbSize.width),
                               (0.5f - clip.y / clip.w * 0.5f) * static_cast<float>(fbSize.height)};
        } else {
            center = camera2D.WorldToScreen(entity.transform.WorldPosition());
        }
        const glm::vec2 delta = mouseFb - center;
        const float distSq = delta.x * delta.x + delta.y * delta.y;
        if (distSq > radiusSq) {
            return;
        }
        if (best == nullptr || distSq < bestDistSq ||
            (distSq == bestDistSq && entity.order > bestOrder)) {
            best = &entity;
            bestDistSq = distSq;
            bestOrder = entity.order;
        }
    });
    return best;
}

struct PickAtResult {
    EntityId uiEntity{};
    gs::Entity* worldEntity = nullptr;
};

// 拾取收口：UI（PickUIEntity）优先 → 3D 射线（仅 3D 视图）→ 2D OBB（仅 2D 视图）。
inline PickAtResult PickEntityAt(gs::Scene& scene, const glm::vec2& mouseFb, bool view3D,
                                 const gs::Camera2D& camera2D, const gs::Camera3D& camera3D,
                                 const gs::Extent2D& fbSize) {
    PickAtResult result;
    result.uiEntity = gs::gui::PickUIEntity(scene, mouseFb);
    if (!result.uiEntity.IsNull()) {
        return result;
    }
    if (view3D) {
        // 先做 3D 世界 UI（射线-平面）拾取，再拾取 3D 网格。
        glm::vec3 rayOrigin{};
        glm::vec3 rayDir{};
        if (MakeCameraRay(camera3D, mouseFb, fbSize, rayOrigin, rayDir)) {
            result.uiEntity = gs::gui::PickUIEntityWorld3D(scene, rayOrigin, rayDir);
            if (!result.uiEntity.IsNull()) {
                return result;
            }
        }
        // 相机图标（Gizmos）优先于网格：点中相机图标直接选中相机实体。
        result.worldEntity = PickCameraEntity(scene, mouseFb, true, camera2D, camera3D, fbSize);
        if (result.worldEntity == nullptr) {
            result.worldEntity = PickMeshEntity3D(scene, camera3D, mouseFb, fbSize);
        }
    } else {
        // WorldSpace 画布拾取（E5：世界 2D 平面）：屏幕→世界点后逆变换到画布 UI 空间命中。
        const glm::vec2 worldPoint = camera2D.ScreenToWorld(mouseFb);
        result.uiEntity = gs::gui::PickUIEntityWorld(scene, worldPoint);
        if (!result.uiEntity.IsNull()) {
            return result;
        }
        result.worldEntity = PickCameraEntity(scene, mouseFb, false, camera2D, camera3D, fbSize);
        if (result.worldEntity == nullptr) {
            result.worldEntity = PickSpriteEntity2D(scene, worldPoint);
        }
    }
    return result;
}

} // namespace gs::editor
