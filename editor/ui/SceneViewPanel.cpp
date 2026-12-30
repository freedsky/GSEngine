#include "editor/ui/SceneViewPanel.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <array>
#include <vector>

#include "imgui.h"

#include "app/EngineContext.h"
#include "core/Log.h"
#include "editor/core/EditorContext.h"
#include "editor/core/ScenePicking.h"
#include "editor/core/UiCameraResolve.h"
#include "editor/ui/EditorLayout.h"
#include "editor/ui/ImGuiBackend.h"
#include "foundation/Lighting/LightingAssembler.h"
#include "foundation/Renderer2DFactory.h"
#include "foundation/Renderer3DFactory.h"
#include "framework/Camera.h"
#include "framework/Light.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/SceneDrawVisitor.h"
#include "foundation/Lighting/LightCollector.h"
#include "render/LightData.h"
#include "render/Camera3D.h"
#include "render/Device.h"
#include "render/GraphicsBackend.h"
#include "render/Framebuffer.h"
#include "render/Mesh.h"
#include "render/Model.h"
#include "render/Renderer2D.h"
#include "render/Renderer3D.h"
#include "render/Texture.h"

#include <glm/gtc/matrix_inverse.hpp>

#include "editor/core/EditorActions.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/gui/GuiRect.h"
#include "framework/gui/GuiRender.h"
#include "framework/gui/UILayout.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UISystem.h"
#include "framework/physics/CharacterController2D.h"
#include "framework/physics/CharacterController3D.h"
#include "framework/physics/Collider2D.h"
#include "framework/physics/Collider3D.h"
#include "framework/physics/Rigidbody2D.h"
#include "framework/physics/Rigidbody3D.h"

namespace gs::editor {
namespace {

// 场景视图背景色（比编辑器画布底色略亮一点，让"画面区域"有边界感）。
constexpr gs::Color kSceneViewClearColor{0.105f, 0.115f, 0.135f, 1.0f};

// 相机缩放钳制区间（与方案书 M2.5 一致；Camera2D 自身允许 [0.01, 100]，这里更保守）。
constexpr float kMinZoom = 0.1f;
constexpr float kMaxZoom = 32.0f;

// ---- M3.6 拾取 / 选中框辅助 ----
constexpr float kSelectionOutlineThicknessPx = 2.0f; // 选中框线宽（屏幕像素，按缩放折算到世界）
constexpr float kEmptyEntityMarkerArmPx = 9.0f;      // 无精灵实体的十字标记臂长（屏幕像素）
constexpr u8 kOverlayLayer = 255;                    // 覆盖层：高于一切常规 layer

// P3-E3：由宿主解析 ScreenSpaceCamera 画布的目标相机（Entity → Camera 组件 + Transform 快照）。
// 3D 视图下目标为空/悬挂且场景无可用相机时兜底编辑器视图相机（缩小预览）；显式无效目标不回落。
gs::gui::UiCameraResolveResult ResolveUiCameraForSceneView(void* context, EntityId targetCamera,
                                                           gs::gui::UiCameraSnapshot& out) {
    auto* resolveCtx = static_cast<SceneViewUiCameraContext*>(context);
    if (resolveCtx == nullptr || resolveCtx->editor == nullptr ||
        resolveCtx->editor->scene == nullptr) {
        return gs::gui::UiCameraResolveResult::Invalid;
    }
    const gs::Camera3D* fallback = resolveCtx->view3D ? resolveCtx->viewCamera3D : nullptr;
    return ResolveUiCameraTargetOrFallback(*resolveCtx->editor->scene, targetCamera, fallback,
                                           out);
}

// 沿 Transform 父链找到实体所属的 UIRoot 画布根（用于 3D 拖动时换算 UI 局部坐标）。
gs::Entity* FindCanvasRootEntity(gs::Scene& scene, gs::Entity& entity) {
    if (entity.Has<gs::gui::UIRoot>()) {
        return &entity;
    }
    gs::gui::UiTree tree;
    tree.Rebuild(scene);
    gs::Entity* current = &entity;
    while (current != nullptr) {
        if (current->Has<gs::gui::UIRoot>()) {
            return current;
        }
        const gs::Transform* parent = current->transform.GetParent();
        if (parent == nullptr) {
            break;
        }
        const auto it = tree.ownerByTransform.find(parent);
        if (it == tree.ownerByTransform.end()) {
            break;
        }
        current = it->second;
    }
    return nullptr;
}

// 绕原点旋转（选中框边条局部偏移用；y 向下的屏幕坐标系里正角 = 顺时针）。
glm::vec2 RotateVec(const glm::vec2& v, float radians) {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return glm::vec2{v.x * c - v.y * s, v.x * s + v.y * c};
}

glm::quat WorldRotationQuat(const gs::Transform& transform) {
    const gs::Transform* chain[64];
    gs::usize count = 0;
    const gs::Transform* current = &transform;
    while (current != nullptr && count < 64) {
        chain[count++] = current;
        current = current->GetParent();
    }
    glm::quat result{1.0f, 0.0f, 0.0f, 0.0f};
    for (gs::usize i = count; i > 0; --i) {
        result = result * chain[i - 1]->GetLocalQuat();
    }
    const float lengthSquared = glm::dot(result, result);
    return lengthSquared > 1.0e-12f ? result / std::sqrt(lengthSquared)
                                    : glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
}

void DrawQuadClipped(gs::IRenderer2D& renderer, const gs::Rect& quad, const glm::vec4& color,
                     u8 layer, u16 order, bool clipped, const gs::Rect& clip) {
    const gs::Rect draw = clipped ? gs::gui::IntersectRects(quad, clip) : quad;
    if (draw.IsEmpty()) {
        return;
    }
    renderer.DrawQuad({draw.x + draw.width * 0.5f, draw.y + draw.height * 0.5f},
                      {draw.width, draw.height}, color, layer, order);
}

void DrawOutlineClipped(gs::IRenderer2D& renderer, const gs::Rect& rect, float thickness,
                        const glm::vec4& color, bool clipped, const gs::Rect& clip,
                        u16 baseOrder) {
    const float width = std::max(rect.width, thickness);
    const float height = std::max(rect.height, thickness);
    const float x = rect.x;
    const float y = rect.y;
    DrawQuadClipped(renderer, gs::Rect{x - thickness * 0.5f, y - thickness * 0.5f,
                                       width + thickness, thickness},
                    color, kOverlayLayer, baseOrder, clipped, clip);
    DrawQuadClipped(renderer, gs::Rect{x - thickness * 0.5f, y + height - thickness * 0.5f,
                                       width + thickness, thickness},
                    color, kOverlayLayer, static_cast<u16>(baseOrder + 1), clipped, clip);
    DrawQuadClipped(renderer, gs::Rect{x - thickness * 0.5f, y - thickness * 0.5f,
                                       thickness, height + thickness},
                    color, kOverlayLayer, static_cast<u16>(baseOrder + 2), clipped, clip);
    DrawQuadClipped(renderer, gs::Rect{x + width - thickness * 0.5f, y - thickness * 0.5f,
                                       thickness, height + thickness},
                    color, kOverlayLayer, static_cast<u16>(baseOrder + 3), clipped, clip);
}

void CollectOverlayEntities(gs::Entity& entity, const gs::gui::UiTree& tree, bool canvasRoot,
                            std::vector<gs::Entity*>& out) {
    if (!entity.active) {
        return;
    }
    if (!canvasRoot && entity.Has<gs::gui::UIRoot>()) {
        return;
    }
    if (const auto* layout = entity.Get<gs::gui::UILayout>();
        layout != nullptr && layout->layoutValid && !layout->worldRect.IsEmpty()) {
        out.push_back(&entity);
    }
    if (const auto* children = tree.ChildrenOf(entity)) {
        for (gs::Entity* child : *children) {
            CollectOverlayEntities(*child, tree, false, out);
        }
    }
}

// ---- 场景相机 Gizmos（M14，Unity 风格 Gizmos）---------------------------------
// Camera 实体在场景视图里画成图标（机身 + 镜头线框）；选中时再画视锥（3D 透视/正交
// 相机取 NDC 8 角反投影成 12 条棱；2D 视图的正交相机画其可视矩形）。全部走 ImDrawList
// 屏幕空间叠加：永远压在画面上、线宽恒为屏幕像素、不依赖 3D 渲染器与物理线框开关。

struct ScreenRectMap {
    ImVec2 min{0.0f, 0.0f};
    glm::vec2 size{0.0f, 0.0f};
    int fbW = 0;
    int fbH = 0;
    [[nodiscard]] ImVec2 FromFb(const glm::vec2& fbPx) const {
        if (fbW <= 0 || fbH <= 0 || size.x <= 0.0f || size.y <= 0.0f) {
            return min;
        }
        return ImVec2{min.x + fbPx.x * size.x / static_cast<float>(fbW),
                      min.y + fbPx.y * size.y / static_cast<float>(fbH)};
    }
};

constexpr ImU32 kCameraGizmoColor = IM_COL32(178, 198, 235, 235);
constexpr ImU32 kCameraGizmoSelectedColor = IM_COL32(255, 209, 56, 255);
constexpr ImU32 kCameraGizmoFrustumColor = IM_COL32(255, 209, 56, 165);

bool ProjectWorld3D(const glm::mat4& viewProjection, const glm::vec3& world, int fbW, int fbH,
                    glm::vec2& outFb) {
    const glm::vec4 clip = viewProjection * glm::vec4{world, 1.0f};
    if (clip.w <= 1.0e-4f) {
        return false; // 场景相机背后
    }
    outFb = glm::vec2{(clip.x / clip.w * 0.5f + 0.5f) * static_cast<float>(fbW),
                      (0.5f - clip.y / clip.w * 0.5f) * static_cast<float>(fbH)};
    return true;
}

// 3D 视图相机图标：按"恒定屏幕尺寸"缩放（10 图标单位 ≈ 10px，随场景相机透视距离/正交
// 半高换算成世界单位），朝向取相机实体世界矩阵的 right/up/forward。
void DrawCameraIcon3D(ImDrawList* dl, const glm::mat4& world, const gs::Camera3D& sceneCamera,
                      const glm::mat4& sceneVp, int fbW, int fbH, const ScreenRectMap& map,
                      ImU32 color) {
    const glm::vec3 position{world[3].x, world[3].y, world[3].z};
    glm::vec3 right{world[0].x, world[0].y, world[0].z};
    glm::vec3 up{world[1].x, world[1].y, world[1].z};
    glm::vec3 forward{-world[2].x, -world[2].y, -world[2].z};
    const auto normalizeOr = [](glm::vec3 value, const glm::vec3& fallback) {
        const float length = glm::length(value);
        return (length > 1.0e-6f && std::isfinite(length)) ? value / length : fallback;
    };
    forward = normalizeOr(forward, glm::vec3{0.0f, 0.0f, -1.0f});
    right = normalizeOr(right, glm::vec3{1.0f, 0.0f, 0.0f});
    up = normalizeOr(up, glm::vec3{0.0f, 1.0f, 0.0f});

    const float distance = glm::length(position - sceneCamera.Position());
    float worldPerPixel = 0.0f;
    if (sceneCamera.IsOrthographic()) {
        worldPerPixel = 2.0f * sceneCamera.OrthoHalfHeight() / static_cast<float>(fbH);
    } else {
        worldPerPixel = 2.0f * distance * std::tan(glm::radians(sceneCamera.FovYDegrees() * 0.5f)) /
                        static_cast<float>(fbH);
    }
    const float unit = std::max(10.0f * worldPerPixel, 1.0e-4f);
    const auto point = [&](float x, float y, float z) {
        return position + right * (x * unit) + up * (y * unit) + forward * (z * unit);
    };
    const auto line = [&](const glm::vec3& a, const glm::vec3& b) {
        glm::vec2 fa{};
        glm::vec2 fb{};
        if (!ProjectWorld3D(sceneVp, a, fbW, fbH, fa) || !ProjectWorld3D(sceneVp, b, fbW, fbH, fb)) {
            return;
        }
        dl->AddLine(map.FromFb(fa), map.FromFb(fb), color, 1.6f);
    };

    // 机身：1.24 × 0.84 × 0.45 图标单位的线框盒（相机原点在镜头口，机身在其后方）。
    const float bx = 0.62f;
    const float by = 0.42f;
    const float z0 = -0.5f;
    const float z1 = -0.05f;
    glm::vec3 box[8];
    for (int i = 0; i < 8; ++i) {
        box[i] = point((i & 1) ? bx : -bx, (i & 2) ? by : -by, (i & 4) ? z1 : z0);
    }
    static constexpr int kBoxEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                             {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& edge : kBoxEdges) {
        line(box[edge[0]], box[edge[1]]);
    }
    // 镜头：机身前脸四角向前收拢的四条棱（透视锥形镜头）。
    const glm::vec3 lensNear[4] = {point(-0.34f, -0.24f, z1), point(0.34f, -0.24f, z1),
                                   point(0.34f, 0.24f, z1), point(-0.34f, 0.24f, z1)};
    const glm::vec3 lensFar[4] = {point(-0.46f, -0.32f, 0.65f), point(0.46f, -0.32f, 0.65f),
                                  point(0.46f, 0.32f, 0.65f), point(-0.46f, 0.32f, 0.65f)};
    for (int i = 0; i < 4; ++i) {
        line(lensNear[i], lensFar[i]);
    }
    // 顶部取景器三角（Unity 相机图标的标志性轮廓）。
    line(point(0.0f, by, -0.25f), point(-0.22f, by + 0.22f, -0.25f));
    line(point(0.0f, by, -0.25f), point(0.22f, by + 0.22f, -0.25f));
    line(point(-0.22f, by + 0.22f, -0.25f), point(0.22f, by + 0.22f, -0.25f));
}

// 3D 视锥：相机自身 ViewProjection 的逆把 NDC 8 角（近 z=-1 / 远 z=+1）反投影到世界，
// 再用场景相机投影成屏幕线段（任一端点在场景相机背后则该棱跳过）。
void DrawCameraFrustum3D(ImDrawList* dl, const gs::Camera& camera, const glm::mat4& world,
                         const glm::mat4& sceneVp, int fbW, int fbH, const ScreenRectMap& map,
                         ImU32 color) {
    gs::Camera3D view;
    camera.ApplyTo(view, world);
    view.SetViewport(gs::Extent2D{fbW, fbH});
    const glm::mat4 inverseVp = glm::inverse(view.GetViewProjection());
    glm::vec3 corners[8];
    for (int i = 0; i < 8; ++i) {
        const glm::vec4 ndc{(i & 1) ? 1.0f : -1.0f, (i & 2) ? 1.0f : -1.0f,
                            (i & 4) ? 1.0f : -1.0f, 1.0f};
        glm::vec4 p = inverseVp * ndc;
        if (std::abs(p.w) < 1.0e-8f) {
            return;
        }
        p /= p.w;
        corners[i] = glm::vec3{p.x, p.y, p.z};
    }
    // 索引位：bit0 = +x，bit1 = +y，bit2 = 远平面（z=+1）。
    static constexpr int kEdges[12][2] = {{0, 1}, {2, 3}, {0, 2}, {1, 3}, {4, 5}, {6, 7},
                                          {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& edge : kEdges) {
        glm::vec2 a{};
        glm::vec2 b{};
        if (!ProjectWorld3D(sceneVp, corners[edge[0]], fbW, fbH, a) ||
            !ProjectWorld3D(sceneVp, corners[edge[1]], fbW, fbH, b)) {
            continue;
        }
        dl->AddLine(map.FromFb(a), map.FromFb(b), color, 1.4f);
    }
}

void DrawCameraGizmo2D(ImDrawList* dl, const gs::Camera& camera, const glm::mat4& world,
                       const gs::Camera2D& camera2D, int fbW, int fbH, const ScreenRectMap& map,
                       bool selected) {
    const glm::vec2 position{world[3].x, world[3].y};
    // 2D 相机只认绕 Z 的旋转：世界矩阵 X 轴的朝向角（屏幕 y 向下，正角顺时针）。
    const float rotation = std::atan2(world[0].y, world[0].x);
    const ImU32 color = selected ? kCameraGizmoSelectedColor : kCameraGizmoColor;
    if (camera.projection == gs::Camera::Projection::Orthographic) {
        // 正交相机：画它的可视矩形（halfH = orthoSize，halfW = orthoSize × 视口宽高比）。
        const float halfH = camera.orthoSize;
        const float halfW = camera.orthoSize * static_cast<float>(fbW) / static_cast<float>(fbH);
        const glm::vec2 local[4] = {{-halfW, -halfH}, {halfW, -halfH}, {halfW, halfH}, {-halfW, halfH}};
        ImVec2 points[4];
        for (int i = 0; i < 4; ++i) {
            const glm::vec2 corner = position + RotateVec(local[i], rotation);
            points[i] = map.FromFb(camera2D.WorldToScreen(corner));
        }
        dl->AddPolyline(points, 4, selected ? kCameraGizmoFrustumColor : IM_COL32(178, 198, 235, 105),
                        ImDrawFlags_Closed, 1.4f);
    }
    // 图标：22×14 像素机身 + 镜头梯形 + 顶部三角（恒定屏幕尺寸，随相机旋转）。
    const ImVec2 center = map.FromFb(camera2D.WorldToScreen(position));
    const auto pixel = [&](float x, float y) {
        const glm::vec2 rotated = RotateVec(glm::vec2{x, y}, rotation);
        return ImVec2{center.x + rotated.x, center.y + rotated.y};
    };
    const ImVec2 body[4] = {pixel(-11.0f, -7.0f), pixel(5.0f, -7.0f), pixel(5.0f, 7.0f),
                            pixel(-11.0f, 7.0f)};
    dl->AddPolyline(body, 4, color, ImDrawFlags_Closed, 1.6f);
    const ImVec2 lens[4] = {pixel(5.0f, -4.0f), pixel(12.0f, -7.0f), pixel(12.0f, 7.0f),
                            pixel(5.0f, 4.0f)};
    dl->AddPolyline(lens, 4, color, ImDrawFlags_Closed, 1.6f);
    dl->AddTriangle(pixel(-7.0f, -7.0f), pixel(-2.0f, -7.0f), pixel(-4.5f, -12.0f), color, 1.6f);
}

// 场景相机 Gizmos 总入口：3D 视图 = 图标（全部相机）+ 视锥（选中相机）；2D 视图 = 图标 +
// 正交可视矩形（选中高亮）。
void DrawSceneCameraGizmos(ImDrawList* dl, gs::Scene& scene, EntityId selectedId, bool is3D,
                           const gs::Camera2D& camera2D, const gs::Camera3D& camera3D, int fbW,
                           int fbH, const ImVec2& imageMin, const ImVec2& avail) {
    if (fbW <= 0 || fbH <= 0 || avail.x <= 0.0f || avail.y <= 0.0f) {
        return;
    }
    const ScreenRectMap map{imageMin, glm::vec2{avail.x, avail.y}, fbW, fbH};
    const glm::mat4 sceneVp = camera3D.GetViewProjection();
    scene.ForEachEntity([&](gs::Entity& entity) {
        if (!entity.active) {
            return;
        }
        const auto* camera = entity.Get<gs::Camera>();
        if (camera == nullptr) {
            return;
        }
        const glm::mat4 world = entity.transform.WorldMatrix();
        const bool selected = !selectedId.IsNull() && entity.id == selectedId;
        if (is3D) {
            if (selected) {
                DrawCameraFrustum3D(dl, *camera, world, sceneVp, fbW, fbH, map,
                                    kCameraGizmoFrustumColor);
            }
            DrawCameraIcon3D(dl, world, camera3D, sceneVp, fbW, fbH, map,
                             selected ? kCameraGizmoSelectedColor : kCameraGizmoColor);
        } else {
            DrawCameraGizmo2D(dl, *camera, world, camera2D, fbW, fbH, map, selected);
        }
    });
}

// 右上角坐标轴指示器（Unity Scene Gizmo 风格）：3D 按场景相机朝向投影 X/Y/Z；2D 固定
// X 向右、Y 向下（世界 y 向下）。纯显示，不拦截鼠标。
void DrawOrientationGizmo(ImDrawList* dl, bool is3D, const gs::Camera3D& camera3D,
                          const ImVec2& imageMin, const ImVec2& avail) {
    if (avail.x < 140.0f || avail.y < 140.0f) {
        return;
    }
    const ImVec2 center{imageMin.x + avail.x - 46.0f, imageMin.y + 46.0f};
    const float radius = 26.0f;
    dl->AddCircleFilled(center, radius + 9.0f, IM_COL32(16, 20, 28, 150), 24);
    struct Axis {
        glm::vec3 viewDir;
        ImU32 color;
        const char* label;
    };
    Axis axes[3];
    if (is3D) {
        const glm::mat3 viewRotation = glm::mat3(camera3D.GetView());
        axes[0] = {viewRotation * glm::vec3{1.0f, 0.0f, 0.0f}, IM_COL32(240, 92, 92, 255), "X"};
        axes[1] = {viewRotation * glm::vec3{0.0f, 1.0f, 0.0f}, IM_COL32(112, 208, 102, 255), "Y"};
        axes[2] = {viewRotation * glm::vec3{0.0f, 0.0f, 1.0f}, IM_COL32(104, 162, 255, 255), "Z"};
    } else {
        axes[0] = {{1.0f, 0.0f, 0.0f}, IM_COL32(240, 92, 92, 255), "X"};
        axes[1] = {{0.0f, -1.0f, 0.0f}, IM_COL32(112, 208, 102, 255), "Y"};
        axes[2] = {{0.0f, 0.0f, 0.0f}, IM_COL32(104, 162, 255, 255), "Z"};
    }
    int order[3] = {0, 1, 2};
    std::sort(order, order + 3, [&](int a, int b) {
        return axes[a].viewDir.z < axes[b].viewDir.z; // 远的先画
    });
    for (int index : order) {
        if (!is3D && index == 2) {
            continue; // 2D 视图 Z 轴垂直屏幕，不画
        }
        const Axis& axis = axes[index];
        const ImVec2 tip{center.x + axis.viewDir.x * radius,
                         center.y - axis.viewDir.y * radius};
        dl->AddLine(center, tip, axis.color, 2.2f);
        dl->AddCircleFilled(tip, 2.6f, axis.color);
        dl->AddText(ImVec2{tip.x + (axis.viewDir.x >= 0.0f ? 5.0f : -13.0f), tip.y - 7.0f},
                    axis.color, axis.label);
    }
}

// 场景收集器：一次 CollectDrawables 把 2D/3D 绘制请求分开收好，再由宿主按
// 「3D 段 → 2D 段」分遍提交（BeginScene/EndScene 配对与绘制顺序全在宿主侧）。
struct SceneViewCollector final : gs::ISceneDrawVisitor {
    std::vector<gs::Sprite> sprites;
    // meshes 保留全部网格（旧消费方兼容：提交顺序不变）；
    // queues 按三队列（不透明 / alpha test 遮罩 / 半透明）分桶（M15.4：追加字段驱动）。
    std::vector<gs::MeshDrawItem> meshes;
    std::array<std::vector<gs::MeshDrawItem>, 3> queues;

    void VisitSprite(const gs::Sprite& sprite) override { sprites.push_back(sprite); }
    void VisitMesh(const gs::MeshDrawItem& item) override {
        meshes.push_back(item);
        queues[static_cast<std::size_t>(gs::ClassifyQueue(item.material))].push_back(item);
    }
};

} // namespace

SceneViewPanel::SceneViewPanel() = default;

SceneViewPanel::~SceneViewPanel() = default;

void SceneViewPanel::Init(EditorContext& ctx) {
    (void)ctx;
    // 每个面板一个独立渲染器实例：BeginScene/EndScene 是有状态的，不能与其他层共用
    // （Renderer2DFactory 的说明）。创建时 GL 上下文已由 Application 建好。
    m_Renderer = gs::CreateSpriteRenderer();
    if (m_Renderer == nullptr) {
        GS_LOG_ERROR("场景视图: 2D 渲染器创建失败（着色器错误见上方日志），场景视图将只显示占位文字");
    }
    // 3D 渲染器可选：失败只降级 3D 网格（2D 精灵/UI 照常），与 Renderer3DFactory 约定一致。
    m_Renderer3D = gs::CreateMeshRenderer();
    if (m_Renderer3D == nullptr) {
        GS_LOG_ERROR("场景视图: 3D 渲染器创建失败（着色器错误见上方日志），3D 网格将不显示");
    }

    // E6.1：世界空间 UI 的 3D 渲染器（无光照 + alpha + 共享深度）+ 单位四边形。
    m_UiRenderer3D = gs::CreateUIRenderer3D();
    if (m_UiRenderer3D == nullptr) {
        GS_LOG_WARN("场景视图: 3D UI 渲染器创建失败（ui 着色器缺失/编译失败？），世界空间 UI 在 3D 视图不显示");
    }
    m_UiQuadMesh = gs::Mesh::Create(gs::MakeQuadMeshData());
    if (m_UiQuadMesh == nullptr) {
        GS_LOG_WARN("场景视图: 3D UI 单位四边形创建失败，世界空间 UI 在 3D 视图不显示");
    }
    // 兜底透视相机：看向原点，M8.2 新建的 3D 对象默认放在原点即可见。
    m_Camera3D.SetPosition({0.0f, 2.5f, 6.0f});
    m_Camera3D.SetTarget({0.0f, 0.0f, 0.0f});
    m_Camera3D.SetUp({0.0f, 1.0f, 0.0f});
    m_Camera3D.SetPerspective(60.0f, 0.1f, 100.0f);
    m_NeedResetView = true;
}

void SceneViewPanel::Shutdown() {
    // 先放 FBO（纹理/帧缓冲）再放渲染器；都必须在 GL 上下文仍存活时执行。
    m_UiText.SetFont(nullptr, nullptr);
    gs::gui::UISystem::Reset();
    m_Framebuffer.reset();
    m_UiQuadMesh.reset();
    m_UiRenderer3D.reset();
    m_Renderer3D.reset();
    m_Renderer.reset();
    m_FramebufferWidth = 0;
    m_FramebufferHeight = 0;
    m_PendingWidth = 0;
    m_PendingHeight = 0;
    m_SettleWidth = 0;
    m_SettleHeight = 0;
    m_Panning = false;
    m_LookDragging = false;
    m_Gizmo.CancelDrag();
}

void SceneViewPanel::ResetView() {
    m_FollowOrigin = true;
    m_NeedResetView = true;
    // 3D 轨道参数一并回默认（与 M8.2 兜底视角 (0, 2.5, 6) 看向原点重合）。
    m_OrbitTarget = glm::vec3{0.0f, 0.0f, 0.0f};
    m_OrbitDistance = 6.5f;
    m_OrbitYaw = 0.0f;
    m_OrbitPitch = 0.3948f;
    m_OrbitDragging = false;
    m_ThreeDPanning = false;
    m_LookDragging = false;
    m_FlySpeed = 6.0f;
    m_Gizmo.CancelDrag();
}

void SceneViewPanel::SetLightBudgetOverride(unsigned int maxLights) {
    if (m_Renderer3D != nullptr) {
        m_Renderer3D->SetLightBudget(maxLights);
    }
}

unsigned int SceneViewPanel::MaxLightsPerObject() const {
    return m_Renderer3D != nullptr ? m_Renderer3D->MaxLightsPerObject() : 0u;
}

unsigned int SceneViewPanel::CurrentLightBudget() const {
    return m_Renderer3D != nullptr ? m_Renderer3D->LightBudget() : 0u;
}

glm::vec3 SceneViewPanel::ComputeOrbitPosition() const {
    // 球坐标：target + (cos(pitch)·sin(yaw), sin(pitch), cos(pitch)·cos(yaw)) · distance。
    // yaw=0、pitch=0.3948、distance=6.5 时相机位于 (0, 2.5, 6)。
    const float cosPitch = std::cos(m_OrbitPitch);
    const glm::vec3 direction{cosPitch * std::sin(m_OrbitYaw), std::sin(m_OrbitPitch),
                              cosPitch * std::cos(m_OrbitYaw)};
    return m_OrbitTarget + direction * m_OrbitDistance;
}

// 每帧更新 3D 段相机：
//   - 3D 视图 + 播放态：有 Camera 组件 → Camera::FindActive 选相机并注入位姿/投影
//     （宿主取相机策略 §3.3 的运行路径）；
//   - 3D 视图 + 编辑态：轨道相机（自由视角，不写场景数据）；
//   - 2D 视图：固定兜底视角（M8.2 基线；2D 所见不随 3D 轨道变化）。
void SceneViewPanel::UpdateCamera3D(EditorContext& ctx) {
    m_UsingSceneCamera = false;
    m_ActiveCameraName.clear();
    // P3-E2：把当前视图中心与相机基向量写进 ctx.sceneView（World Space 画布创建摆位唯一来源）。
    const auto publishSceneView = [&](bool view3D, const glm::vec3& center) {
        EditorSceneViewInfo& info = ctx.sceneView;
        info.valid = true;
        info.view3D = view3D;
        info.center = center;
        if (!view3D) {
            info.right = glm::vec3{1.0f, 0.0f, 0.0f};
            info.up = glm::vec3{0.0f, 1.0f, 0.0f};
            info.normal = glm::vec3{0.0f, 0.0f, 1.0f};
            return;
        }
        // 相机世界基向量来自 GL 视图矩阵（V = R^T）：行 0/1/2 = right/up/back（+Z 朝相机）。
        const glm::mat4 view = m_Camera3D.GetView();
        const auto rowVec = [&view](int row) {
            return glm::vec3{view[0][row], view[1][row], view[2][row]};
        };
        const auto safeNorm = [](const glm::vec3& v, const glm::vec3& fallback) {
            const float len = glm::length(v);
            return len > 1.0e-5f ? v / len : fallback;
        };
        info.right = safeNorm(rowVec(0), glm::vec3{1.0f, 0.0f, 0.0f});
        info.up = safeNorm(rowVec(1), glm::vec3{0.0f, 1.0f, 0.0f});
        info.normal = safeNorm(rowVec(2), glm::vec3{0.0f, 0.0f, 1.0f});
    };
    if (m_ViewMode == ViewMode::ThreeD && m_FreeCameraActive) {
        m_Camera3D.SetPosition(m_FreeCameraPos);
        m_Camera3D.SetTarget(m_FreeCameraTarget);
        m_Camera3D.SetUp({0.0f, 1.0f, 0.0f});
        m_Camera3D.SetPerspective(55.0f, 0.1f, 220.0f);
        m_Camera3D.SetViewport(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
        publishSceneView(true, m_FreeCameraTarget);
        return;
    }
    if (m_ViewMode == ViewMode::ThreeD && (ctx.play.IsRunning() || m_ForceSceneCamera) &&
        ctx.scene != nullptr) {
        if (gs::Entity* cameraEntity = gs::Camera::FindActive(*ctx.scene)) {
            if (const auto* camera = cameraEntity->Get<gs::Camera>(); camera != nullptr) {
                camera->ApplyTo(m_Camera3D, cameraEntity->transform.WorldMatrix());
                m_UsingSceneCamera = true;
                m_ActiveCameraName = cameraEntity->name;
                m_SceneCameraClearColor = camera->clearColor;
            }
        }
    }
    if (!m_UsingSceneCamera) {
        if (m_ViewMode == ViewMode::ThreeD) {
            m_Camera3D.SetPosition(ComputeOrbitPosition());
            m_Camera3D.SetTarget(m_OrbitTarget);
        } else {
            m_Camera3D.SetPosition({0.0f, 2.5f, 6.0f});
            m_Camera3D.SetTarget({0.0f, 0.0f, 0.0f});
        }
        m_Camera3D.SetUp({0.0f, 1.0f, 0.0f});
        m_Camera3D.SetPerspective(m_SceneCameraSettings.fovDegrees, m_SceneCameraSettings.nearPlane,
                                  m_SceneCameraSettings.farPlane);
    }
    m_Camera3D.SetViewport(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
    if (m_ViewMode == ViewMode::ThreeD) {
        glm::vec3 center = m_OrbitTarget;
        if (m_UsingSceneCamera) {
            // 场景相机：取相机前方一个轨道距离处的点作为当前视图中心。
            const glm::mat4 view = m_Camera3D.GetView();
            const glm::vec3 back{view[0][2], view[1][2], view[2][2]};
            center = m_Camera3D.Position() - back * std::max(m_OrbitDistance, 1.0f);
        }
        publishSceneView(true, center);
    } else {
        const glm::vec2 pos = m_Camera.Position();
        publishSceneView(false, glm::vec3{pos.x, pos.y, 0.0f});
    }
}

bool SceneViewPanel::MapWindowToViewport(const glm::vec2& windowPos,
                                         glm::vec2& outViewportPx) const noexcept {
    if (!m_ImageRectValid || m_FramebufferWidth <= 0 || m_FramebufferHeight <= 0 ||
        m_ImageScreenSize.x <= 0.0f || m_ImageScreenSize.y <= 0.0f) {
        return false;
    }
    const float scaleX = static_cast<float>(m_FramebufferWidth) / m_ImageScreenSize.x;
    const float scaleY = static_cast<float>(m_FramebufferHeight) / m_ImageScreenSize.y;
    outViewportPx = glm::vec2{(windowPos.x - m_ImageScreenMin.x) * scaleX,
                              (windowPos.y - m_ImageScreenMin.y) * scaleY};
    return true;
}

bool SceneViewPanel::WindowPointInsideImage(const glm::vec2& windowPos) const noexcept {
    if (!m_ImageRectValid || m_ImageScreenSize.x <= 0.0f || m_ImageScreenSize.y <= 0.0f) {
        return false;
    }
    const glm::vec2 local = windowPos - m_ImageScreenMin;
    return local.x >= 0.0f && local.y >= 0.0f && local.x < m_ImageScreenSize.x &&
           local.y < m_ImageScreenSize.y;
}

void SceneViewPanel::ApplyCameraState(glm::vec2 position, float zoom,
                                      unsigned long long loadSerial) {
    const float clamped = std::clamp(zoom, kMinZoom, kMaxZoom);
    m_Camera.SetZoom(clamped);
    m_Camera.SetPosition(position);
    m_FollowOrigin = false;
    m_NeedResetView = false;
    m_SeenLoadSerial = loadSerial; // 当前场景已经是"用户视角"，首帧不要自动重置
}

// 场景视图网格（M4.3）：32 世界单位一格，视野外裁剪；缩放过小时按 2 倍稀疏，
// 保证屏幕上的格距不小于约 12px。用 layer 0 / order 0 的纯色细条画，由调用方放在
// 独立的 BeginScene/EndScene 段里先提交（见 RenderScene），保证永远在场景精灵之下。
void SceneViewPanel::DrawGrid() {
    if (m_Renderer == nullptr || m_FramebufferWidth <= 0 || m_FramebufferHeight <= 0) {
        return;
    }
    const float zoom = std::max(m_Camera.Zoom(), 0.0001f);
    const glm::vec2 topLeft = m_Camera.ScreenToWorld({0.0f, 0.0f});
    const glm::vec2 bottomRight = m_Camera.ScreenToWorld(
        {static_cast<float>(m_FramebufferWidth), static_cast<float>(m_FramebufferHeight)});
    const float minX = std::min(topLeft.x, bottomRight.x);
    const float maxX = std::max(topLeft.x, bottomRight.x);
    const float minY = std::min(topLeft.y, bottomRight.y);
    const float maxY = std::max(topLeft.y, bottomRight.y);

    // 基础格距 32 世界单位；屏幕上小于 12px 就翻倍，直到够看清（过远时自动稀疏）。
    float spacing = 32.0f;
    while (spacing * zoom < 12.0f) {
        spacing *= 2.0f;
    }
    // 再密也不提交超过 ~360 条线：极端视野（超大窗口/超远相机）下再翻倍。
    const auto lineCount = [&](float lo, float hi) {
        return static_cast<int>(std::floor(hi / spacing)) - static_cast<int>(std::ceil(lo / spacing)) + 1;
    };
    while ((lineCount(minX, maxX) + lineCount(minY, maxY)) > 360) {
        spacing *= 2.0f;
    }

    const float thickness = 1.0f / zoom; // 屏幕 1px
    const glm::vec4 gridColor{0.205f, 0.225f, 0.265f, 1.0f};
    const glm::vec4 axisColor{0.30f, 0.33f, 0.385f, 1.0f};
    const float height = maxY - minY;
    const float width = maxX - minX;
    const float centerY = (minY + maxY) * 0.5f;
    const float centerX = (minX + maxX) * 0.5f;

    const auto firstIndex = [spacing](float value) {
        return static_cast<int>(std::ceil(value / spacing));
    };
    const auto lastIndex = [spacing](float value) {
        return static_cast<int>(std::floor(value / spacing));
    };

    for (int i = firstIndex(minX); i <= lastIndex(maxX); ++i) {
        const float x = static_cast<float>(i) * spacing;
        const glm::vec4 color = (i == 0) ? axisColor : gridColor;
        m_Renderer->DrawQuad({x, centerY}, {thickness, height + thickness}, color, 0, 0);
    }
    for (int i = firstIndex(minY); i <= lastIndex(maxY); ++i) {
        const float y = static_cast<float>(i) * spacing;
        const glm::vec4 color = (i == 0) ? axisColor : gridColor;
        m_Renderer->DrawQuad({centerX, y}, {width + thickness, thickness}, color, 0, 0);
    }
}

void SceneViewPanel::SetForcedViewport(int width, int height) noexcept {
    m_ForcedWidth = width > 0 ? width : 0;
    m_ForcedHeight = height > 0 ? height : 0;
}

void SceneViewPanel::SetFreeCamera(const glm::vec3& position, const glm::vec3& target) noexcept {
    m_FreeCameraActive = true;
    m_FreeCameraPos = position;
    m_FreeCameraTarget = target;
}

void SceneViewPanel::ClearFreeCamera() noexcept { m_FreeCameraActive = false; }

void SceneViewPanel::SetSceneCameraSettings(const SceneCameraSettings& settings) {
    SceneCameraSettings next = settings;
    next.fovDegrees = std::isfinite(next.fovDegrees)
                          ? std::clamp(next.fovDegrees, 20.0f, 120.0f)
                          : 60.0f;
    next.nearPlane = std::isfinite(next.nearPlane) ? std::clamp(next.nearPlane, 0.01f, 5.0f) : 0.1f;
    next.farPlane = std::isfinite(next.farPlane) ? std::clamp(next.farPlane, 50.0f, 5000.0f) : 100.0f;
    if (next.farPlane <= next.nearPlane + 1.0f) {
        next.farPlane = next.nearPlane + 1.0f;
    }
    next.orbitMaxDistance = std::isfinite(next.orbitMaxDistance)
                                ? std::clamp(next.orbitMaxDistance, 10.0f, 2000.0f)
                                : 200.0f;
    m_SceneCameraSettings = next;
    // 收小最远距离时同步收拢当前轨道距离，避免「滚轮推不回去」。
    m_OrbitDistance = std::clamp(m_OrbitDistance, 0.4f, m_SceneCameraSettings.orbitMaxDistance);
}

void SceneViewPanel::SetOrbitPoseFromDirection(const glm::vec3& cameraPosition,
                                               const glm::vec3& forward,
                                               float distance) noexcept {
    const float forwardLen = glm::length(forward);
    if (forwardLen < 1.0e-6f) {
        return;
    }
    const glm::vec3 f = forward / forwardLen;
    const float dist = distance > 0.05f ? distance : m_OrbitDistance;
    // 轨道相机：position = target + dir·distance，dir 指向相机（即 -forward）。
    m_OrbitTarget = cameraPosition + f * dist;
    m_OrbitDistance = dist;
    const glm::vec3 dir = -f;
    m_OrbitPitch = std::clamp(std::asin(std::clamp(dir.y, -1.0f, 1.0f)), -1.45f, 1.45f);
    m_OrbitYaw = std::atan2(dir.x, dir.z);
    m_OrbitDragging = false;
    m_LookDragging = false;
    m_ThreeDPanning = false;
    m_FollowOrigin = false;
}

bool SceneViewPanel::ReadbackFrame(std::vector<gs::u8>& outRGBA) const {
    if (m_Framebuffer == nullptr || !m_Framebuffer->IsValid()) {
        return false;
    }
    return m_Framebuffer->ReadPixels(outRGBA);
}

bool SceneViewPanel::EnsureFramebuffer(EditorContext& ctx, int width, int height) {
    (void)ctx;
    if (m_Framebuffer == nullptr) {
        gs::FramebufferDesc desc;
        desc.width = width;
        desc.height = height;
        desc.filter = gs::TextureFilter::Linear; // 编辑器缩放后画面平滑（不做像素完美）
        desc.depth = true;      // M8.2：3D 段需要深度测试
        desc.sampleable = true; // 供 ImGui 采样场景视图颜色（GL 忽略；VK 转 SHADER_READ_ONLY）
        m_Framebuffer = gs::CreateFramebuffer(desc);
        if (m_Framebuffer == nullptr) {
            GS_LOG_ERROR("场景视图: 创建离屏目标失败 ({}x{})", width, height);
            return false;
        }
    } else if (m_FramebufferWidth != width || m_FramebufferHeight != height) {
        if (!m_Framebuffer->Resize(width, height)) {
            GS_LOG_ERROR("场景视图: 离屏目标重建失败 ({}x{})", width, height);
            m_Framebuffer.reset();
            m_FramebufferWidth = 0;
            m_FramebufferHeight = 0;
            return false;
        }
    }
    m_FramebufferWidth = width;
    m_FramebufferHeight = height;
    return m_Framebuffer->IsValid();
}

void SceneViewPanel::RenderScene(EditorContext& ctx) {
    if (ctx.scene == nullptr || m_Renderer == nullptr) {
        return;
    }
    // M9.7：控制台 physics.toggle 只改共享标志，面板每帧把开关同步到两套调试绘制器。
    m_DebugDraw.SetEnabled(ctx.physicsWireframeVisible);
    m_DebugDraw3D.SetEnabled(ctx.physicsWireframeVisible);
    // 面板被隐藏（视图菜单取消勾选 / 右上角关闭）：跳过离屏渲染，别为空面板白付一帧。
    // 重新显示时 Draw 会把最新可用区写进 m_PendingWidth/Height，尺寸/场景代次照常对齐。
    if (!ctx.showSceneView) {
        return;
    }
    // M16.0：帧哈希模式由外部固定离屏尺寸（没有 ImGui 帧来记录面板可用区）。
    if (m_ForcedWidth > 0 && m_ForcedHeight > 0) {
        m_PendingWidth = m_ForcedWidth;
        m_PendingHeight = m_ForcedHeight;
    }
    // 面板折叠/最小化：可用区 ≤0，不渲染（也不把 0 传给 FBO::Resize）。
    if (m_PendingWidth <= 0 || m_PendingHeight <= 0) {
        return;
    }

    const bool sizeMatches = (m_Framebuffer != nullptr &&
                              m_FramebufferWidth == m_PendingWidth &&
                              m_FramebufferHeight == m_PendingHeight);
    if (!sizeMatches) {
        if (m_Framebuffer == nullptr) {
            // 首次：立即创建
            if (!EnsureFramebuffer(ctx, m_PendingWidth, m_PendingHeight)) {
                return;
            }
            m_SettleWidth = m_PendingWidth;
            m_SettleHeight = m_PendingHeight;
        } else if (m_SettleWidth == m_PendingWidth && m_SettleHeight == m_PendingHeight) {
            // 连续两帧尺寸一致：重建（期间若尺寸仍在变，继续沿用旧 FBO 拉伸显示）
            if (!EnsureFramebuffer(ctx, m_PendingWidth, m_PendingHeight)) {
                return;
            }
        } else {
            m_SettleWidth = m_PendingWidth;
            m_SettleHeight = m_PendingHeight;
        }
    }

    if (m_Framebuffer == nullptr || !m_Framebuffer->IsValid() ||
        m_FramebufferWidth <= 0 || m_FramebufferHeight <= 0) {
        return;
    }

    // 场景切换（打开/新建）→ 自动重置视角，面板之间不需要互相通知。
    if (ctx.files.LoadSerial() != m_SeenLoadSerial) {
        m_SeenLoadSerial = ctx.files.LoadSerial();
        m_NeedResetView = true;
    }

    m_Camera.SetViewport(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
    // P3-E3：安装 ScreenSpaceCamera 目标相机解析器（宿主规则：自动 FindActive / 悬挂回落 / 显式无效不画）。
    m_UiCameraResolveCtx.editor = &ctx;
    m_UiCameraResolveCtx.viewCamera3D = &m_Camera3D;
    m_UiCameraResolveCtx.view3D = (m_ViewMode == ViewMode::ThreeD);
    gs::gui::UiCameraResolver cameraResolver;
    cameraResolver.context = &m_UiCameraResolveCtx;
    cameraResolver.resolve = &ResolveUiCameraForSceneView;
    gs::gui::SetUiCameraResolver(cameraResolver);
    gs::gui::UISystem::BeginFrame(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});

    const bool view3D = (m_ViewMode == ViewMode::ThreeD);
    // 2D 视图：ScreenSpaceCamera 画布按屏幕空间预览（否则 2D 视图下切换相机模式会完全不可见）；
    // 3D 视图：走目标相机 3D 平面。
    gs::gui::SetUiSsCamera2DPreview(!view3D);
    // 播放态注入当前视图相机作为世界 UI 指针来源；编辑态不注入（Overlay-only 拾取链不变）。
    if (ctx.play.IsRunning()) {
        gs::gui::UiWorldPointerSource source;
        if (view3D) {
            source.camera3d = &m_Camera3D;
        } else {
            source.camera2d = &m_Camera;
        }
        gs::gui::UISystem::SetWorldPointerSource(source);
    } else {
        gs::gui::UISystem::SetWorldPointerSource(gs::gui::UiWorldPointerSource{});
    }
    // M15.3/M15.6：Shadow 四象限调试档只在 3D 视图生效（2D 视图不展示级联图）；
    // 调试视图档位转发给 3D 渲染器（Normals/Depth/Overdraw 走着色器诊断分支并跳过阴影/后处理，
    // ShadowCascades 复用四象限叠加通路）。
    const gs::RenderDebugView debugView = m_RenderDebugView;
    const bool shadowOverlay = (m_ShadowDebugView ||
                                debugView == gs::RenderDebugView::ShadowCascades) &&
                               view3D;
    if (m_Renderer3D != nullptr) {
        m_Renderer3D->SetRenderDebugView(debugView);
        m_Renderer3D->SetDebugShadowView(shadowOverlay);
    }
    if (m_NeedResetView) {
        // 重置视角 / 切场景：3D 轨道相机也回默认参数（2D 相机在下面复位）。
        m_OrbitTarget = glm::vec3{0.0f, 0.0f, 0.0f};
        m_OrbitDistance = 6.5f;
        m_OrbitYaw = 0.0f;
        m_OrbitPitch = 0.3948f;
    }

    if (m_NeedResetView || m_FollowOrigin) {
        // 初始/未操作视角：相机中心 = 画面中心，zoom = 1 → 世界 (0,0) 落在画面左上角，
        // 与引擎 2D "原点左上、y 向下" 的坐标约定一致。
        // 只要用户还没手动平移/缩放，面板尺寸一变就重新对齐原点（解决首帧 FBO 尺寸
        // 从兜底大小收敛到停靠后的真实大小导致的视角偏移）。
        m_Camera.SetZoom(1.0f);
        m_Camera.SetPosition({static_cast<float>(m_FramebufferWidth) * 0.5f,
                              static_cast<float>(m_FramebufferHeight) * 0.5f});
        m_FollowOrigin = true;
        m_NeedResetView = false;
    }

    // 3D 段相机（轨道 / 播放态场景相机 / 2D 视图固定兜底）在清屏前定好：
    // 播放态使用场景 Camera 组件时，清屏色也取该相机的 clearColor。
    UpdateCamera3D(ctx);
    m_UiCameraResolveCtx.view3D = view3D;
    gs::Color clearColor = kSceneViewClearColor;
    if (view3D && m_UsingSceneCamera) {
        clearColor = gs::Color{m_SceneCameraClearColor.r, m_SceneCameraClearColor.g,
                               m_SceneCameraClearColor.b, m_SceneCameraClearColor.a};
    } else if (view3D && m_FreeCameraActive) {
        // M16.3 走查：天空底色取 demo_lighting 场景相机清屏色（便于目测地形轮廓）。
        clearColor = gs::Color{0.2f, 0.27f, 0.4f, 1.0f};
    }

    gs::IDevice& device = ctx.engine.device;

    m_Framebuffer->Bind(); // Bind 内部已把视口设成 FBO 尺寸
    device.SetViewport(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
    device.SetClearColor(clearColor);
    device.Clear();
    m_Framebuffer->ClearDepth(); // 深度清到 1.0（3D 段之前；2D 段不依赖深度测试）

    // 编辑态只刷新世界矩阵，绝不调 Scene::Update（否则 Animator 等组件会自己动起来）。
    ctx.scene->RefreshTransforms();

    // 收集所有绘制请求（Scene 不认识渲染器；分遍与提交顺序归本面板）。
    SceneViewCollector collector;
    ctx.scene->CollectDrawables(collector);

    // 网格单独成一段先画完：网格与无纹理实体的排序键完全相同（layer 0 / order 0 /
    // 同一张 1×1 白纹理），单批内排序会落到 y 键上——视野下半部的网格线中心更靠下，
    // 于是会被排到实体后面，看起来像"新建实体在网格/背景之后"。分成两段提交后，
    // 网格永远先于场景精灵落屏，与排序键无关。
    // 2D 网格只在 2D 视图绘制：3D 透视视角下世界网格没有对应平面，不画。
    if (!view3D) {
        m_Renderer->BeginScene(m_Camera);
        DrawGrid();
        m_Renderer->EndScene();
    }

    // 3D 段：先于 2D 精灵提交（本期限制：2D 精灵与网格分遍绘制、不共享深度测试，
    // 2D 精灵永远浮在 3D 网格之上；网格本身在 2D 网格之后提交，覆盖其下的网格线）。
    // EndScene 已约定恢复 2D 状态（深度关、混合开），失败/无网格时整段跳过。
    // M15.2：3D 视图中选中 Light 时始终画范围可视化（与物理线框开关解耦）。
    const gs::Entity* selectedEntity = ctx.scene->Find(ctx.selection.Primary());
    const gs::Light* selectedLight =
        (view3D && selectedEntity != nullptr && selectedEntity->active)
            ? selectedEntity->Get<gs::Light>()
            : nullptr;
    // M15.6 LightRanges 档：画全部活动 Light 的范围线框（选中 Light 仍保留）。
    const bool showAllLightRanges = (debugView == gs::RenderDebugView::LightRanges);
    const bool lightDebugActive = selectedLight != nullptr || showAllLightRanges;
    m_DebugDraw3D.SetEnabled(ctx.physicsWireframeVisible || lightDebugActive || shadowOverlay);
    bool has3DDebugDrawables = false;
    if (m_DebugDraw3D.IsEnabled()) {
        ctx.scene->ForEachEntity([&](gs::Entity& entity) {
            if (has3DDebugDrawables || !entity.active || entity.Has<gs::gui::UILayout>()) {
                return;
            }
            if (entity.Get<gs::Collider3D>() != nullptr ||
                entity.Get<gs::CharacterController3D>() != nullptr) {
                has3DDebugDrawables = true;
            }
        });
    }
    if (m_Renderer3D != nullptr &&
        (!collector.meshes.empty() || has3DDebugDrawables || lightDebugActive ||
         shadowOverlay)) {
        m_Camera3D.SetViewport(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
        // M15.1：场景光照组件 → LightStack → 3D 渲染器（无组件时 Assembler 给兼容默认光）。
        // M15.3：宿主按当前相机计算级联矩阵/切分/混合带与 bias 后写入 LightStack.shadows。
        gs::LightCollector lightCollector;
        ctx.scene->CollectLights(lightCollector);
        gs::LightStack lightStack = gs::LightingAssembler::Assemble(lightCollector);
        gs::CascadedShadow::ApplyToLightStack(lightStack, m_Camera3D, m_ShadowSettings);
        lightStack.shadows.cascadeDebugView = m_CascadeDebugView;
        lightStack.debugView = debugView;
        lightStack.debugDepthRange = m_DebugDepthRange;
        m_Renderer3D->SetLightStack(lightStack);
        // M15.5：后处理链配置（关链=旧路径）；场景存在 AmbientLight 时曝光由其 exposure 注入。
        {
            gs::PostChainDesc postDesc = m_PostDesc;
            if (postDesc.enabled && lightCollector.ambient.present) {
                postDesc.tonemap.exposure = lightCollector.ambient.exposure;
            }
            m_Renderer3D->SetPostChain(postDesc);
        }
        m_Renderer3D->BeginScene(m_Camera3D);
        // M15.4：按三队列提交（不透明 → alpha test 遮罩 → 半透明）；渲染器内部再做半透明
        // 视深度排序与逐 pass 状态切换。材质随 MeshDrawItem 透传（管线状态 + alpha 阈值）。
        const auto submitMesh = [&](const gs::MeshDrawItem& item) {
            if (item.mesh == nullptr) {
                return; // 网格尚未回填（无图形后端/缓存创建失败）
            }
            if (item.receiveLight) {
                m_Renderer3D->DrawMesh(*item.mesh, item.model, item.texture, item.tint,
                                       item.material);
            } else {
                m_Renderer3D->DrawMeshUnlit(*item.mesh, item.model, item.texture, item.tint,
                                            item.material);
            }
        };
        for (const auto& queue : collector.queues) {
            for (const gs::MeshDrawItem& item : queue) {
                submitMesh(item);
            }
        }
        m_DebugDraw3D.Begin(*m_Renderer3D);
        if (ctx.physicsWireframeVisible) {
            m_DebugDraw3D.SetUnlit(false); // 物理线框保持原有受光行为
            DrawPhysicsDebug3D(ctx);
        }
        if (lightDebugActive) {
            m_DebugDraw3D.SetUnlit(true); // 范围线框走自发光，避免被场景光压黑
            DrawLightDebug3D(ctx, showAllLightRanges);
        }
        m_DebugDraw3D.End();
        m_Renderer3D->EndScene();
        // M15.6：拷出最近一帧统计（逐 pass GPU 计时 / 计数扩展），供渲染设置浮窗与 prof render 读。
        m_LastStats = m_Renderer3D->Stats();
    }

    // 3D 世界 UI 段（E6.1）：在 3D 网格之后、2D 精灵之前，共享深度（可被 3D 遮挡）。
    if (view3D && m_UiRenderer3D != nullptr && m_UiQuadMesh != nullptr) {
        m_Camera3D.SetViewport(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
        m_UiRenderer3D->BeginScene(m_Camera3D);
        gs::gui::RenderUIWorld3D(*ctx.scene, *m_UiRenderer3D, *m_UiQuadMesh, &m_UiText);
        m_UiRenderer3D->EndScene();
    }

    // 2D 段：场景精灵 + 物理线框 + 选中覆盖层（layer 255，压在 2D 画面之上）。
    m_Renderer->BeginScene(m_Camera);
    for (const gs::Sprite& sprite : collector.sprites) {
        m_Renderer->DrawSprite(sprite);
    }
    if (!view3D) {
        m_DebugDraw.Begin(*m_Renderer, &m_UiText);
        DrawPhysicsDebug(ctx);
        m_DebugDraw.End();
    }
    DrawSelectionOverlay(ctx);
    m_Renderer->EndScene();

    // 3D 视图选中框（M8.3）：网格实体的包围盒 12 条棱，经 3D 相机投影后以屏幕空间细线
    // 画在 2D 段之后（单独一段画布相机，不依赖 3D 渲染器是否支持线框绘制）。
    if (view3D) {
        DrawMeshSelectionBox3D(ctx);
    }

    // 通用 UI（M1）：Overlay 画布用独立屏幕相机段；WorldSpace 画布用场景相机 + 画布平面在
    // 世界坐标中绘制（E5）。m_Camera 同时是 2D 精灵段相机，保证世界 UI 与精灵同一世界平面对齐。
    // UISystem 视口已在 RenderScene 开头 BeginFrame 过（整帧共用同一视口）。
    gs::gui::RenderUI(*ctx.scene, *m_Renderer, &m_UiText, gs::gui::kDefaultUILayer,
                      view3D ? nullptr : &m_Camera);
    DrawUIEditOverlays(ctx);

    m_Framebuffer->Unbind();
    // 把视口还给窗口默认帧缓冲（ImGui 随后要用）；清屏色由 EditorLayer 重新设置。
    device.SetViewport(ctx.engine.windowSize);
}

void SceneViewPanel::DrawPhysicsDebug(EditorContext& ctx) {
    if (ctx.scene == nullptr || !m_DebugDraw.IsEnabled()) {
        return;
    }
    const float zoom = std::max(m_Camera.Zoom(), 0.0001f);
    const float thickness = std::max(1.0f / zoom, 0.75f);
    ctx.scene->ForEachEntity([&](gs::Entity& entity) {
        if (!entity.active) {
            return;
        }
        const gs::Collider2D* collider = entity.Get<gs::Collider2D>();
        if (collider == nullptr || entity.Has<gs::gui::UILayout>()) {
            return;
        }
        const gs::Rigidbody2D* body = entity.Get<gs::Rigidbody2D>();
        glm::vec4 baseColor{0.55f, 0.80f, 1.0f, 0.92f}; // 无刚体 = 静态
        if (body != nullptr) {
            switch (body->type) {
                case gs::Rigidbody2D::Type::Static:
                    baseColor = glm::vec4{0.55f, 0.80f, 1.0f, 0.92f};
                    break;
                case gs::Rigidbody2D::Type::Dynamic:
                    baseColor = glm::vec4{0.35f, 1.0f, 0.55f, 0.95f};
                    break;
                case gs::Rigidbody2D::Type::Kinematic:
                    baseColor = glm::vec4{0.78f, 0.62f, 1.0f, 0.95f};
                    break;
            }
        }
        const glm::vec4 triggerColor{1.0f, 0.80f, 0.25f, 0.95f};

        glm::vec2 bodyPos = entity.transform.WorldPosition();
        float bodyRot = entity.transform.WorldRotation();
        if (ctx.physicsSystem2D != nullptr &&
            ctx.physicsSystem2D->TryGetBodyPose(entity.id, bodyPos, bodyRot)) {
            // M9.8：播放期线框取物理体真实位姿（与 Transform 不一致本身就是调试信号）。
        }
        const std::vector<gs::ShapeDesc2D> shapes = collider->ToShapeDescs2D();
        for (const gs::ShapeDesc2D& shapeDesc : shapes) {
            if (!gs::Collider2D::ValidateShape(shapeDesc)) {
                continue;
            }
            const glm::vec4 color = shapeDesc.isTrigger ? triggerColor : baseColor;
            const glm::vec2 offset = RotateVec(shapeDesc.offset, bodyRot);
            const glm::vec2 center = bodyPos + offset;
            const float shapeRot = bodyRot + shapeDesc.radians;
            const auto toWorld = [&](const glm::vec2& local) {
                return center + RotateVec(local, shapeRot);
            };
            switch (shapeDesc.type) {
                case gs::ShapeType2D::Box: {
                    const glm::vec2 half = shapeDesc.halfExtents;
                    const glm::vec2 local[4] = {
                        {-half.x, -half.y},
                        {half.x, -half.y},
                        {half.x, half.y},
                        {-half.x, half.y},
                    };
                    glm::vec2 points[4];
                    for (int i = 0; i < 4; ++i) {
                        points[i] = toWorld(local[i]);
                    }
                    m_DebugDraw.Polygon(points, 4, color, true, thickness);
                    break;
                }
                case gs::ShapeType2D::Circle:
                    m_DebugDraw.Circle(center, shapeDesc.radius, color, 24, thickness);
                    break;
                case gs::ShapeType2D::Capsule: {
                    const float halfSegment =
                        std::max(shapeDesc.height - 2.0f * shapeDesc.radius, 0.0f) * 0.5f;
                    constexpr int kHalfSegments = 8;
                    std::vector<glm::vec2> points;
                    points.reserve(2 * (kHalfSegments + 1));
                    for (int i = 0; i <= kHalfSegments; ++i) {
                        const float angle = 3.14159265358979323846f +
                                            3.14159265358979323846f * static_cast<float>(i) /
                                                static_cast<float>(kHalfSegments);
                        points.push_back(toWorld(
                            glm::vec2{std::cos(angle) * shapeDesc.radius,
                                      -halfSegment + std::sin(angle) * shapeDesc.radius}));
                    }
                    for (int i = 0; i <= kHalfSegments; ++i) {
                        const float angle = 3.14159265358979323846f * static_cast<float>(i) /
                                            static_cast<float>(kHalfSegments);
                        points.push_back(toWorld(
                            glm::vec2{std::cos(angle) * shapeDesc.radius,
                                      halfSegment + std::sin(angle) * shapeDesc.radius}));
                    }
                    m_DebugDraw.Polygon(points.data(), points.size(), color, true, thickness);
                    break;
                }
                case gs::ShapeType2D::Polygon: {
                    glm::vec2 points[gs::ShapeDesc2D::kMaxPolygonVertices];
                    for (gs::u8 i = 0; i < shapeDesc.vertexCount; ++i) {
                        points[i] = toWorld(shapeDesc.vertices[i]);
                    }
                    m_DebugDraw.Polygon(points, shapeDesc.vertexCount, color, true, thickness);
                    break;
                }
            }
        }
        m_DebugDraw.Cross(bodyPos, 3.0f / zoom, baseColor, thickness);
    });

    // M9.5：角色控制器胶囊轮廓 + 地面/台阶探测射线（所见即所得调参）。
    ctx.scene->ForEachEntity([&](gs::Entity& entity) {
        if (!entity.active) {
            return;
        }
        const gs::CharacterController2D* controller =
            entity.Get<gs::CharacterController2D>();
        if (controller == nullptr || entity.Has<gs::gui::UILayout>()) {
            return;
        }
        glm::vec2 center = entity.transform.WorldPosition();
        if (ctx.physicsSystem2D != nullptr) {
            glm::vec2 physicsCenter{0.0f, 0.0f};
            if (ctx.physicsSystem2D->TryGetCharacterPose(entity.id, physicsCenter)) {
                center = physicsCenter;
            }
        }
        const float radius = controller->radius;
        const float halfHeight = controller->height * 0.5f;
        const float halfSegment = std::max(halfHeight - radius, 0.0f);
        constexpr int kHalfSegments = 8;
        constexpr float kPi = 3.14159265358979323846f;
        std::vector<glm::vec2> points;
        points.reserve(2 * (kHalfSegments + 1));
        for (int i = 0; i <= kHalfSegments; ++i) {
            const float angle =
                kPi + kPi * static_cast<float>(i) / static_cast<float>(kHalfSegments);
            points.push_back(center + glm::vec2{std::cos(angle) * radius,
                                                -halfSegment + std::sin(angle) * radius});
        }
        for (int i = 0; i <= kHalfSegments; ++i) {
            const float angle = kPi * static_cast<float>(i) /
                                static_cast<float>(kHalfSegments);
            points.push_back(center + glm::vec2{std::cos(angle) * radius,
                                                halfSegment + std::sin(angle) * radius});
        }
        glm::vec4 bodyColor{0.45f, 0.85f, 1.0f, 0.95f}; // 空中
        if (controller->IsGrounded()) {
            bodyColor = glm::vec4{0.35f, 1.0f, 0.55f, 0.95f};
        } else if (controller->IsOnSteepSlope()) {
            bodyColor = glm::vec4{1.0f, 0.55f, 0.25f, 0.95f};
        }
        m_DebugDraw.Polygon(points.data(), points.size(), bodyColor, true, thickness);
        m_DebugDraw.Cross(center, 3.0f / zoom, bodyColor, thickness);

        const auto drawProbe = [&](const gs::CharacterController2D::ProbeDebug& probe,
                                   const glm::vec4& rayColor) {
            if (!probe.active) {
                return;
            }
            m_DebugDraw.Line(probe.from, probe.to, rayColor, thickness);
            if (probe.hit) {
                const float n = glm::length(probe.normal);
                m_DebugDraw.Cross(probe.point, 3.0f / zoom, rayColor, thickness);
                if (n > 1.0e-5f) {
                    const glm::vec2 normal = probe.normal / n;
                    const float arrow = std::max(controller->skinWidth * 3.0f, 8.0f / zoom);
                    m_DebugDraw.Line(probe.point, probe.point + normal * arrow, rayColor,
                                     thickness);
                }
            }
        };
        const glm::vec4 groundColor{1.0f, 0.95f, 0.4f, 0.85f};
        const glm::vec4 stepColor{1.0f, 0.45f, 0.75f, 0.85f};
        const glm::vec4 slopeColor{1.0f, 0.55f, 0.25f, 0.85f};
        drawProbe(controller->GroundProbe(), groundColor);
        drawProbe(controller->StepProbe(), stepColor);

        // M9.8 编辑态调参参考线：选中角色时按当前组件参数实时绘制地面探测/台阶/坡度容差
        // （所见即所得；播放态由上面的真实探测线接管）。
        if (ctx.IsEditable() && ctx.selection.IsSelected(entity.id)) {
            const float bottomY = center.y + halfHeight;
            if (!controller->GroundProbe().active) {
                constexpr float kGroundProbeSlopeDeg = 85.0f;
                const float groundRange =
                    halfSegment +
                    (radius + controller->skinWidth) /
                        std::cos(kGroundProbeSlopeDeg * kPi / 180.0f) +
                    1.0e-3f;
                const glm::vec2 end{center.x, center.y + groundRange};
                m_DebugDraw.Line(center, end, groundColor, thickness);
                m_DebugDraw.Cross(end, 3.0f / zoom, groundColor, thickness);
            }
            if (!controller->StepProbe().active && controller->stepHeight > 0.0f) {
                const float fixedDt = std::isfinite(ctx.engine.fixedDt) && ctx.engine.fixedDt > 0.0f
                                          ? ctx.engine.fixedDt
                                          : (1.0f / 60.0f);
                const float reach = radius + controller->moveSpeed * fixedDt + controller->skinWidth;
                const float lowY = bottomY - controller->skinWidth;
                const float highY = bottomY - controller->stepHeight - controller->skinWidth;
                m_DebugDraw.Line(glm::vec2{center.x - reach, lowY},
                                 glm::vec2{center.x + reach, lowY}, stepColor, thickness);
                m_DebugDraw.Line(glm::vec2{center.x - reach, highY},
                                 glm::vec2{center.x + reach, highY}, stepColor, thickness);
                const float bx = center.x + radius;
                const float tick = 4.0f / zoom;
                m_DebugDraw.Line(glm::vec2{bx, bottomY},
                                 glm::vec2{bx, bottomY - controller->stepHeight}, stepColor,
                                 thickness);
                m_DebugDraw.Line(glm::vec2{bx - tick, bottomY}, glm::vec2{bx + tick, bottomY},
                                 stepColor, thickness);
                m_DebugDraw.Line(glm::vec2{bx - tick, bottomY - controller->stepHeight},
                                 glm::vec2{bx + tick, bottomY - controller->stepHeight}, stepColor,
                                 thickness);
            }
            if (controller->maxSlopeAngle > 0.0f) {
                const float angle =
                    glm::radians(std::clamp(controller->maxSlopeAngle, 0.0f, 89.0f));
                const float length = std::max(halfHeight * 1.5f, radius * 3.0f);
                const glm::vec2 foot{center.x, bottomY};
                const glm::vec2 dir{std::cos(angle), -std::sin(angle)};
                m_DebugDraw.Line(foot, foot + glm::vec2{dir.x * length, dir.y * length},
                                 slopeColor, thickness);
                m_DebugDraw.Line(foot, foot + glm::vec2{-dir.x * length, dir.y * length},
                                 slopeColor, thickness);
            }
        }
    });
}

void SceneViewPanel::DrawPhysicsDebug3D(EditorContext& ctx) {
    if (ctx.scene == nullptr || !m_DebugDraw3D.IsEnabled()) {
        return;
    }
    ctx.scene->ForEachEntity([&](gs::Entity& entity) {
        if (!entity.active) {
            return;
        }
        const gs::Collider3D* collider = entity.Get<gs::Collider3D>();
        if (collider == nullptr || entity.Has<gs::gui::UILayout>() ||
            entity.tag == "terrain_chunk" || entity.tag == "world_terrain") {
            // M17.5/R2.4：内部地形渲染 chunk 的全分辨率 concave_mesh 不做调试线框（开销过大且遮挡地形）。
            return;
        }
        const gs::Rigidbody3D* body = entity.Get<gs::Rigidbody3D>();
        glm::vec4 baseColor{0.55f, 0.80f, 1.0f, 1.0f}; // 无刚体 = 静态
        if (body != nullptr) {
            switch (body->type) {
                case gs::Rigidbody3D::Type::Static:
                    baseColor = glm::vec4{0.55f, 0.80f, 1.0f, 1.0f};
                    break;
                case gs::Rigidbody3D::Type::Dynamic:
                    baseColor = glm::vec4{0.35f, 1.0f, 0.55f, 1.0f};
                    break;
                case gs::Rigidbody3D::Type::Kinematic:
                    baseColor = glm::vec4{0.78f, 0.62f, 1.0f, 1.0f};
                    break;
            }
        }
        const glm::vec4 triggerColor{1.0f, 0.80f, 0.25f, 1.0f};

        const gs::ShapeDesc3D shapeDesc = collider->ToShapeDesc3D();
        if (!gs::Collider3D::ValidateShape(shapeDesc)) {
            return;
        }
        const glm::vec4 color = shapeDesc.isTrigger ? triggerColor : baseColor;
        glm::vec3 bodyPos = entity.transform.WorldPosition3D();
        glm::quat bodyRot = WorldRotationQuat(entity.transform);
        if (ctx.physicsSystem3D != nullptr &&
            ctx.physicsSystem3D->TryGetBodyPose(entity.id, bodyPos, bodyRot)) {
            // M9.8：播放期线框取物理体真实位姿（与 Transform 不一致本身就是调试信号）。
        }
        const glm::vec3 center = bodyPos + bodyRot * shapeDesc.offset;
        const glm::quat shapeRot = glm::normalize(bodyRot * shapeDesc.rotation);
        switch (shapeDesc.type) {
            case gs::ShapeType3D::Box:
                m_DebugDraw3D.Box(center, shapeDesc.halfExtents * 2.0f, shapeRot, color);
                break;
            case gs::ShapeType3D::Sphere:
                m_DebugDraw3D.Sphere(center, shapeDesc.radius, color);
                break;
            case gs::ShapeType3D::Capsule:
                m_DebugDraw3D.Capsule(center, shapeDesc.radius, shapeDesc.height, shapeRot, color);
                break;
            case gs::ShapeType3D::Cylinder:
                m_DebugDraw3D.Cylinder(center, shapeDesc.radius, shapeDesc.height, shapeRot, color);
                break;
            case gs::ShapeType3D::Plane: {
                const float normalLength = glm::length(shapeDesc.planeNormal);
                if (!(normalLength > 1.0e-6f)) {
                    break;
                }
                const glm::vec3 localNormal = shapeDesc.planeNormal / normalLength;
                const glm::vec3 planePoint =
                    center + shapeRot * (localNormal * shapeDesc.planeDistance);
                const glm::vec3 planeNormal = shapeRot * localNormal;
                m_DebugDraw3D.Plane(planePoint, planeNormal, 5.0f, color);
                break;
            }
            case gs::ShapeType3D::Mesh:
            case gs::ShapeType3D::ConcaveMesh:
                m_DebugDraw3D.MeshWireframe(center, shapeRot, shapeDesc.meshVertices,
                                            shapeDesc.meshVertexCount, shapeDesc.meshIndices,
                                            shapeDesc.meshTriangleCount * 3, color);
                break;
        }
    });

    // M9.6：角色控制器胶囊轮廓 + 地面/台阶探测（所见即所得调参）。
    ctx.scene->ForEachEntity([&](gs::Entity& entity) {
        if (!entity.active || entity.Has<gs::gui::UILayout>()) {
            return;
        }
        const gs::CharacterController3D* controller =
            entity.Get<gs::CharacterController3D>();
        if (controller == nullptr) {
            return;
        }
        glm::vec3 center = entity.transform.WorldPosition3D();
        glm::quat rotation = WorldRotationQuat(entity.transform);
        if (ctx.physicsSystem3D != nullptr) {
            glm::vec3 physicsCenter{0.0f, 0.0f, 0.0f};
            glm::quat physicsRotation{1.0f, 0.0f, 0.0f, 0.0f};
            if (ctx.physicsSystem3D->TryGetCharacterPose(entity.id, physicsCenter,
                                                         physicsRotation)) {
                center = physicsCenter;
                rotation = physicsRotation;
            }
        }
        glm::vec4 bodyColor{0.45f, 0.85f, 1.0f, 0.95f}; // 空中
        if (controller->IsGrounded()) {
            bodyColor = glm::vec4{0.35f, 1.0f, 0.55f, 0.95f};
        } else if (controller->IsOnSteepSlope()) {
            bodyColor = glm::vec4{1.0f, 0.55f, 0.25f, 0.95f};
        }
        m_DebugDraw3D.Capsule(center, controller->radius, controller->height, rotation,
                              bodyColor, 16, 0.02f);
        const auto drawProbe = [&](const gs::CharacterController3D::ProbeDebug& probe,
                                   const glm::vec4& rayColor) {
            if (!probe.active) {
                return;
            }
            m_DebugDraw3D.Line(probe.from, probe.to, rayColor, 0.02f);
            if (probe.hit) {
                const float n = glm::length(probe.normal);
                if (n > 1.0e-5f) {
                    const glm::vec3 normal = probe.normal / n;
                    const float arrow = std::max(controller->skinWidth * 3.0f, 0.15f);
                    m_DebugDraw3D.Line(probe.point, probe.point + normal * arrow, rayColor,
                                       0.02f);
                }
            }
        };
        const glm::vec4 groundColor{1.0f, 0.95f, 0.4f, 0.85f};
        const glm::vec4 stepColor{1.0f, 0.45f, 0.75f, 0.85f};
        const glm::vec4 slopeColor{1.0f, 0.55f, 0.25f, 0.85f};
        drawProbe(controller->GroundProbe(), groundColor);
        drawProbe(controller->StepProbe(), stepColor);

        // M9.8 编辑态调参参考线（选中角色时显示；播放态由真实探测线接管）。
        if (ctx.IsEditable() && ctx.selection.IsSelected(entity.id)) {
            const float halfHeight = controller->height * 0.5f;
            const float bottomY = center.y - halfHeight;
            if (!controller->GroundProbe().active) {
                const float range = halfHeight + controller->skinWidth + 1.0e-3f;
                m_DebugDraw3D.Line(center, glm::vec3{center.x, center.y - range, center.z},
                                   groundColor, 0.02f);
            }
            if (!controller->StepProbe().active && controller->stepHeight > 0.0f) {
                m_DebugDraw3D.Box(
                    glm::vec3{center.x, bottomY + controller->stepHeight * 0.5f, center.z},
                    glm::vec3{controller->radius * 2.0f, controller->stepHeight,
                              controller->radius * 2.0f},
                    rotation, stepColor, 0.02f);
                const float bx =
                    center.x + controller->radius + std::max(controller->radius * 0.5f, 0.08f);
                m_DebugDraw3D.Line(glm::vec3{bx, bottomY, center.z},
                                   glm::vec3{bx, bottomY + controller->stepHeight, center.z},
                                   stepColor, 0.02f);
            }
            if (controller->slopeLimit > 0.0f) {
                const float angle =
                    glm::radians(std::clamp(controller->slopeLimit, 0.0f, 89.0f));
                const float length =
                    std::max(controller->radius * 3.0f, 0.4f) + controller->stepHeight;
                const float horizontal = std::cos(angle) * length;
                const float rise = std::sin(angle) * length;
                const glm::vec3 foot{center.x, bottomY, center.z};
                m_DebugDraw3D.Line(foot, foot + glm::vec3{horizontal, rise, 0.0f}, slopeColor,
                                   0.02f);
                m_DebugDraw3D.Line(foot, foot + glm::vec3{-horizontal, rise, 0.0f}, slopeColor,
                                   0.02f);
                m_DebugDraw3D.Line(foot, foot + glm::vec3{0.0f, rise, horizontal}, slopeColor,
                                   0.02f);
                m_DebugDraw3D.Line(foot, foot + glm::vec3{0.0f, rise, -horizontal}, slopeColor,
                                   0.02f);
            }
        }
    });
}

// M15.2 光源范围可视化（选中 Light 或 LightRanges 档全量，使用 DebugDraw3D 自发光线框）：
//   太阳   → 从光源位置沿照射方向（本地 -Z）画一根方向箭头线；
//   点光   → 半径 = range 的三轴圆环线框球（3 个坐标平面的大圆）；
//   聚光   → 以 range 为锥长、外锥半角为张角的线框锥（底面圆环 + 8 条母线 + 内锥环）；
//   颜色   → 取光源颜色提亮（保持默认暖黄可辨），线宽随场景尺度略加粗避免远看消失。
// M15.6：allLights=true 时遍历场景全部活动 Light（RenderDebugView::LightRanges 档）。
void SceneViewPanel::DrawLightDebug3D(EditorContext& ctx, bool allLights) {
    if (ctx.scene == nullptr) {
        return;
    }
    const auto drawOne = [this](const gs::Light& lightRef, const glm::mat4& world) {
    const gs::Light* light = &lightRef;
    const glm::vec3 position{world[3].x, world[3].y, world[3].z};
    glm::vec3 toLight{world[2].x, world[2].y, world[2].z};
    float length = glm::length(toLight);
    toLight = length > 1.0e-5f ? toLight / length : glm::vec3{0.0f, 1.0f, 0.0f};
    const glm::vec3 shine = -toLight; // 实际照射方向

    const glm::vec3 base = glm::clamp(light->color * (0.55f + 0.45f * light->intensity), 0.25f, 1.0f);
    const glm::vec4 color{std::max(base.r, 0.85f), std::max(base.g, 0.72f), std::max(base.b, 0.25f),
                          1.0f};

    if (light->type == gs::Light::Type::Sun) {
        const float arrowLength = 2.5f;
        const glm::vec3 tip = position + shine * arrowLength;
        m_DebugDraw3D.Line(position, tip, color, 0.035f);
        const glm::vec3 reference = std::fabs(shine.y) < 0.99f ? glm::vec3{0.0f, 1.0f, 0.0f}
                                                               : glm::vec3{1.0f, 0.0f, 0.0f};
        const glm::vec3 side = glm::normalize(glm::cross(shine, reference));
        const glm::vec3 up = glm::normalize(glm::cross(side, shine));
        const glm::vec3 back = tip - shine * 0.35f;
        m_DebugDraw3D.Line(tip, back + side * 0.18f, color, 0.03f);
        m_DebugDraw3D.Line(tip, back - side * 0.18f, color, 0.03f);
        m_DebugDraw3D.Line(tip, back + up * 0.18f, color, 0.03f);
        m_DebugDraw3D.Line(tip, back - up * 0.18f, color, 0.03f);
        return;
    }

    const float range = std::max(light->range, 0.01f);
    const float thickness = std::max(range * 0.006f, 0.025f);
    m_DebugDraw3D.Sphere(position, range, glm::vec4{color.r, color.g, color.b, 1.0f}, 24, thickness);

    if (light->type == gs::Light::Type::Spot) {
        const float outerDeg = std::clamp(light->spotOuter, 0.5f, 89.0f);
        const float innerDeg = std::clamp(light->spotInner, 0.0f, outerDeg);
        const glm::vec3 reference = std::fabs(shine.y) < 0.99f ? glm::vec3{0.0f, 1.0f, 0.0f}
                                                               : glm::vec3{1.0f, 0.0f, 0.0f};
        const glm::vec3 side = glm::normalize(glm::cross(shine, reference));
        const glm::vec3 up = glm::normalize(glm::cross(side, shine));

        const auto drawCone = [&](float halfAngleDeg, float coneLength, float lineWidth,
                                  const glm::vec4& coneColor) {
            const float radius = std::tan(glm::radians(halfAngleDeg)) * coneLength;
            const int segments = 32;
            const glm::vec3 center = position + shine * coneLength;
            glm::vec3 previous{};
            for (int i = 0; i <= segments; ++i) {
                const float angle = (6.28318530718f / static_cast<float>(segments)) *
                                    static_cast<float>(i % segments);
                const glm::vec3 rim = center + side * (std::cos(angle) * radius) +
                                      up * (std::sin(angle) * radius);
                if (i > 0) {
                    m_DebugDraw3D.Line(previous, rim, coneColor, lineWidth);
                }
                if (i % 4 == 0 && i < segments) {
                    m_DebugDraw3D.Line(position, rim, coneColor, lineWidth);
                }
                previous = rim;
            }
        };
        drawCone(outerDeg, range, thickness, color);
        if (innerDeg > 0.5f && innerDeg < outerDeg - 0.25f) {
            drawCone(innerDeg, range * 0.999f, thickness * 0.75f,
                     glm::vec4{color.r * 0.8f, color.g * 0.9f, color.b, 1.0f});
        }
        // 从光源位置到锥底中轴的方向线，帮助辨识朝向。
        m_DebugDraw3D.Line(position, position + shine * range, color, thickness * 0.75f);
    }
    };
    if (allLights) {
        ctx.scene->ForEachEntity([&](gs::Entity& entity) {
            if (!entity.active) {
                return;
            }
            const gs::Light* light = entity.Get<gs::Light>();
            if (light == nullptr) {
                return;
            }
            drawOne(*light, entity.transform.WorldMatrix());
        });
        return;
    }
    gs::Entity* entity = ctx.scene->Find(ctx.selection.Primary());
    if (entity == nullptr || !entity->active) {
        return;
    }
    const gs::Light* light = entity->Get<gs::Light>();
    if (light == nullptr) {
        return;
    }
    drawOne(*light, entity->transform.WorldMatrix());
}

// 阴影调试档的分界带可视化（M15.3.5）已在着色器内完成（按级联平涂红/橙/绿/蓝，
// 混合带渐变；UBO misc.y 由 m_CascadeDebugView 控制），不再使用场景线框。

void SceneViewPanel::DrawSelectionOverlay(EditorContext& ctx) {
    if (m_Renderer == nullptr || ctx.scene == nullptr || ctx.selection.Primary().IsNull()) {
        return;
    }
    gs::Entity* entity = ctx.scene->Find(ctx.selection.Primary());
    if (entity == nullptr) {
        return;
    }
    // UI 实体在屏幕空间段用解析矩形绘制选中框（见 DrawUISelectionOverlay）。
    if (entity->Has<gs::gui::UILayout>()) {
        return;
    }
    // 纯 3D 实体（只有 MeshRenderer，无 2D 精灵）：不画 2D 选中框/十字；
    // 3D 视图的包围盒 12 棱选中框由 DrawMeshSelectionBox3D 在 2D 段之后单独绘制。
    if (entity->Get<gs::SpriteRenderer>() == nullptr && entity->Has<gs::MeshRenderer>()) {
        return;
    }

    const float zoom = std::max(m_Camera.Zoom(), 0.0001f);
    const float thickness = kSelectionOutlineThicknessPx / zoom;
    const glm::vec4 outlineColor{1.0f, 0.82f, 0.22f, 1.0f};
    // 所有精灵提交之后再申请 order 区间 + layer=255：保证选中框压在画面上。
    const u16 baseOrder = m_Renderer->AllocateOrderRange(4);

    if (const auto* sprite = entity->Get<gs::SpriteRenderer>(); sprite != nullptr) {
        const WorldObb obb = ComputeSpriteWorldObb(*entity, *sprite);
        // 边条走 DrawSprite（可带 rotation）：四条边随实体一起旋转，与精灵画面对齐。
        // DrawQuad 没有旋转参数，用它只能画轴对齐框（旋转 45° 时就会像"贴错图"）。
        const auto drawEdge = [&](const glm::vec2& localOffset, const glm::vec2& size,
                                  u16 order) {
            gs::Sprite line;
            line.texture = nullptr; // 纯色四边形（渲染器内部用 1×1 白纹理）
            line.position = obb.center + RotateVec(localOffset, obb.rotation);
            line.size = size;
            line.tint = outlineColor;
            line.rotation = obb.rotation;
            line.layer = kOverlayLayer;
            line.order = order;
            m_Renderer->DrawSprite(line);
        };
        // 上 / 下 / 左 / 右四条边（局部坐标系里的偏移，整体再旋 θ）。
        drawEdge({0.0f, -obb.half.y}, {obb.half.x * 2.0f + thickness, thickness},
                 static_cast<u16>(baseOrder + 0));
        drawEdge({0.0f, obb.half.y}, {obb.half.x * 2.0f + thickness, thickness},
                 static_cast<u16>(baseOrder + 1));
        drawEdge({-obb.half.x, 0.0f}, {thickness, obb.half.y * 2.0f + thickness},
                 static_cast<u16>(baseOrder + 2));
        drawEdge({obb.half.x, 0.0f}, {thickness, obb.half.y * 2.0f + thickness},
                 static_cast<u16>(baseOrder + 3));
        return;
    }

    // 没有渲染组件的实体（空实体 / 逻辑实体）：画一个十字标记。
    const glm::vec2 position = entity->transform.WorldPosition();
    const float arm = kEmptyEntityMarkerArmPx / zoom;
    m_Renderer->DrawQuad({position.x, position.y}, {arm * 2.0f, thickness}, outlineColor,
                         kOverlayLayer, baseOrder);
    m_Renderer->DrawQuad({position.x, position.y}, {thickness, arm * 2.0f}, outlineColor,
                         kOverlayLayer, static_cast<u16>(baseOrder + 1));
}

// 3D 模式选中框（M8.3 §8.3.5）：选中实体带 MeshRenderer 时，取单位立方体 × size 的
// 8 个角经 3D 相机投影到 FBO 像素，12 条棱各画一条旋转细长四边形（屏幕空间画布相机，
// 与 UI 覆盖层同一套 2D 渲染通路）。任一端点在相机背后（clip.w <= 0）的棱跳过。
void SceneViewPanel::DrawMeshSelectionBox3D(EditorContext& ctx) {
    if (m_Renderer == nullptr || ctx.scene == nullptr || ctx.selection.Primary().IsNull()) {
        return;
    }
    if (m_FramebufferWidth <= 0 || m_FramebufferHeight <= 0) {
        return;
    }
    gs::Entity* entity = ctx.scene->Find(ctx.selection.Primary());
    if (entity == nullptr) {
        return;
    }
    const auto* mesh = entity->Get<gs::MeshRenderer>();
    if (mesh == nullptr) {
        return;
    }

    const glm::mat4 model = mesh->ModelMatrix(entity->transform.WorldMatrix());
    // 模型实体（M10）：包围盒取模型 AABB；图元仍是 [-0.5, 0.5]^3。
    glm::vec3 localMin{-0.5f};
    glm::vec3 localMax{0.5f};
    if (!mesh->modelPath.empty()) {
        if (mesh->model == nullptr || !mesh->model->IsValid()) {
            return;
        }
        localMin = mesh->model->BoundsMin();
        localMax = mesh->model->BoundsMax();
    }
    const glm::mat4 viewProjection = m_Camera3D.GetViewProjection();
    const float width = static_cast<float>(m_FramebufferWidth);
    const float height = static_cast<float>(m_FramebufferHeight);

    glm::vec2 screen[8];
    bool visible[8];
    for (int i = 0; i < 8; ++i) {
        const glm::vec3 local{(i & 1) ? localMax.x : localMin.x, (i & 2) ? localMax.y : localMin.y,
                              (i & 4) ? localMax.z : localMin.z};
        const glm::vec4 clip = viewProjection * (model * glm::vec4{local, 1.0f});
        visible[i] = clip.w > 1.0e-4f;
        if (visible[i]) {
            const float ndcX = clip.x / clip.w;
            const float ndcY = clip.y / clip.w;
            screen[i] = glm::vec2{(ndcX * 0.5f + 0.5f) * width, (0.5f - ndcY * 0.5f) * height};
        }
    }

    static constexpr int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                          {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};

    const gs::Extent2D viewport{m_FramebufferWidth, m_FramebufferHeight};
    const gs::Camera2D canvas = gs::gui::MakeCanvasCamera(viewport, 1.0f);
    m_Renderer->BeginScene(canvas);
    const u16 baseOrder = m_Renderer->AllocateOrderRange(12);
    const glm::vec4 outlineColor{1.0f, 0.82f, 0.22f, 1.0f};
    const float thickness = kSelectionOutlineThicknessPx;
    for (int e = 0; e < 12; ++e) {
        const int a = kEdges[e][0];
        const int b = kEdges[e][1];
        if (!visible[a] || !visible[b]) {
            continue;
        }
        const glm::vec2 delta = screen[b] - screen[a];
        const float length = glm::length(delta);
        if (!(length > 1.0e-4f)) {
            continue;
        }
        gs::Sprite line;
        line.texture = nullptr;
        line.position = (screen[a] + screen[b]) * 0.5f;
        line.size = glm::vec2{length, thickness};
        line.tint = outlineColor;
        line.rotation = std::atan2(delta.y, delta.x);
        line.layer = kOverlayLayer;
        line.order = static_cast<u16>(baseOrder + e);
        m_Renderer->DrawSprite(line);
    }
    m_Renderer->EndScene();
}

void SceneViewPanel::DrawUIEditOverlays(EditorContext& ctx) {
    if (m_Renderer == nullptr || ctx.scene == nullptr || !ctx.IsEditable()) {
        return;
    }
    const gs::Extent2D viewport{m_FramebufferWidth, m_FramebufferHeight};
    if (viewport.width == 0 || viewport.height == 0) {
        return;
    }

    gs::gui::UiTree tree;
    tree.Rebuild(*ctx.scene);

    const glm::vec4 selectedColor{1.0f, 0.82f, 0.22f, 1.0f};
    const glm::vec4 normalColor{0.38f, 0.72f, 1.0f, 0.62f};
    const EntityId selectedId = ctx.selection.Primary();
    for (gs::Entity* rootEntity : tree.roots) {
        const auto* root = rootEntity->Get<gs::gui::UIRoot>();
        if (root == nullptr || !rootEntity->active) {
            continue;
        }
        // 3D 视图：WorldSpace / ScreenSpaceCamera 按解算后的 canvasWorld/canvasPerUnit 把 UI
        // 矩形投影到屏幕绘制选框（E6.6 / E3.4）；Overlay 为屏幕空间画布，落到下方屏幕空间选框。
        if (m_ViewMode == ViewMode::ThreeD && root->canvasWorldValid) {
            std::vector<gs::Entity*> worldEntities3D;
            CollectOverlayEntities(*rootEntity, tree, true, worldEntities3D);
            if (worldEntities3D.empty()) {
                continue;
            }
            const glm::mat4& canvasWorld = root->canvasWorld;
            const float perUnit = root->canvasPerUnit > 0.000001f ? root->canvasPerUnit : 0.01f;
            const glm::mat4 vp = m_Camera3D.GetViewProjection();
            const float fbW = static_cast<float>(m_FramebufferWidth);
            const float fbH = static_cast<float>(m_FramebufferHeight);
            const float refX = root->canvasRect.width > 0.0f
                                   ? root->canvasRect.width
                                   : (root->referenceResolution.x > 0.0f
                                          ? root->referenceResolution.x
                                          : 1280.0f);
            const float refY = root->canvasRect.height > 0.0f
                                   ? root->canvasRect.height
                                   : (root->referenceResolution.y > 0.0f
                                          ? root->referenceResolution.y
                                          : 720.0f);
            auto projectUi = [&](glm::vec2 ui, glm::vec2& out) {
                const glm::vec3 local{(ui.x - refX * 0.5f) * perUnit,
                                      -(ui.y - refY * 0.5f) * perUnit, 0.0f};
                const glm::vec4 clip = vp * (canvasWorld * glm::vec4{local, 1.0f});
                if (clip.w <= 1.0e-4f) {
                    return false;
                }
                out = glm::vec2{(clip.x / clip.w * 0.5f + 0.5f) * fbW,
                                (0.5f - clip.y / clip.w * 0.5f) * fbH};
                return true;
            };
            const gs::Camera2D cam = gs::gui::MakeCanvasCamera(viewport, 1.0f);
            m_Renderer->BeginScene(cam);
            for (gs::Entity* entity : worldEntities3D) {
                const auto* layout = entity->Get<gs::gui::UILayout>();
                if (layout == nullptr) {
                    continue;
                }
                const gs::Rect r = layout->worldRect;
                glm::vec2 c0, c1, c2, c3;
                if (!projectUi({r.x, r.y}, c0) || !projectUi({r.Right(), r.y}, c1) ||
                    !projectUi({r.Right(), r.Bottom()}, c2) ||
                    !projectUi({r.x, r.Bottom()}, c3)) {
                    continue;
                }
                const bool selected = !selectedId.IsNull() && entity->id == selectedId;
                const glm::vec4 color = selected ? selectedColor : normalColor;
                const float thickness = selected ? kSelectionOutlineThicknessPx : 1.0f;
                const glm::vec2 corners[5] = {c0, c1, c2, c3, c0};
                const u16 baseOrder = m_Renderer->AllocateOrderRange(4);
                for (int e = 0; e < 4; ++e) {
                    const glm::vec2 d = corners[e + 1] - corners[e];
                    const float len = glm::length(d);
                    if (!(len > 1.0e-4f)) {
                        continue;
                    }
                    gs::Sprite line;
                    line.texture = nullptr;
                    line.position = (corners[e] + corners[e + 1]) * 0.5f;
                    line.size = glm::vec2{len, thickness};
                    line.tint = color;
                    line.rotation = std::atan2(d.y, d.x);
                    line.layer = kOverlayLayer;
                    line.order = static_cast<u16>(baseOrder + e);
                    m_Renderer->DrawSprite(line);
                }
            }
            m_Renderer->EndScene();
            continue;
        }
        // 2D 视图：ScreenSpaceCamera 走屏幕空间预览选框（按视口高度适配居中，与 RenderUI 一致）。
        if (m_ViewMode == ViewMode::TwoD &&
            root->renderMode == gs::gui::UIRootRenderMode::ScreenSpaceCamera &&
            gs::gui::HasUiSsCamera2DPreview()) {
            std::vector<gs::Entity*> overlayEntities;
            CollectOverlayEntities(*rootEntity, tree, true, overlayEntities);
            if (overlayEntities.empty()) {
                continue;
            }
            const float refX =
                root->canvasRect.width > 0.0f ? root->canvasRect.width : 1280.0f;
            const float refY =
                root->canvasRect.height > 0.0f ? root->canvasRect.height : 720.0f;
            const float scale = static_cast<float>(viewport.height) / std::max(refY, 1.0f);
            gs::Camera2D camera;
            camera.SetViewport(viewport);
            camera.SetZoom(scale);
            camera.SetPosition({refX * 0.5f, refY * 0.5f});
            m_Renderer->BeginScene(camera);
            for (gs::Entity* entity : overlayEntities) {
                const auto* layout = entity->Get<gs::gui::UILayout>();
                if (layout == nullptr) {
                    continue;
                }
                const bool selected = !selectedId.IsNull() && entity->id == selectedId;
                const float thickness = (selected ? kSelectionOutlineThicknessPx : 1.0f) / scale;
                const u16 baseOrder = m_Renderer->AllocateOrderRange(4);
                DrawOutlineClipped(*m_Renderer, layout->worldRect, thickness,
                                   selected ? selectedColor : normalColor, layout->hasClip,
                                   layout->clipRect, baseOrder);
            }
            m_Renderer->EndScene();
            continue;
        }
        // 2D 视图：仅 WorldSpace 走世界平面；SS-Camera 已在上面走屏幕空间预览。
        if (root->renderMode != gs::gui::UIRootRenderMode::Overlay) {
            if (root->renderMode != gs::gui::UIRootRenderMode::WorldSpace || !root->worldPlaneValid) {
                continue;
            }
            std::vector<gs::Entity*> worldEntities;
            CollectOverlayEntities(*rootEntity, tree, true, worldEntities);
            if (worldEntities.empty()) {
                continue;
            }
            const glm::vec2 worldOrigin = root->worldOrigin;
            const glm::vec2 worldPivot = root->worldPivot;
            const float worldPerUnit = root->worldPerUnit;
            const float worldRot = root->worldRotation;
            const float cosR = std::cos(worldRot);
            const float sinR = std::sin(worldRot);
            auto uiToWorld = [&](const glm::vec2& ui) {
                const glm::vec2 rel = (ui - worldPivot) * worldPerUnit;
                return worldOrigin +
                       glm::vec2{rel.x * cosR - rel.y * sinR, rel.x * sinR + rel.y * cosR};
            };
            m_Renderer->BeginScene(m_Camera);
            const float invZoom = 1.0f / std::max(m_Camera.Zoom(), 0.0001f);
            for (gs::Entity* entity : worldEntities) {
                const auto* layout = entity->Get<gs::gui::UILayout>();
                if (layout == nullptr) {
                    continue;
                }
                const glm::vec2 a = uiToWorld({layout->worldRect.x, layout->worldRect.y});
                const glm::vec2 b =
                    uiToWorld({layout->worldRect.Right(), layout->worldRect.Bottom()});
                const gs::Rect worldRect{std::min(a.x, b.x), std::min(a.y, b.y),
                                         std::abs(b.x - a.x), std::abs(b.y - a.y)};
                const bool selected = !selectedId.IsNull() && entity->id == selectedId;
                const float thickness =
                    (selected ? kSelectionOutlineThicknessPx : 1.0f) * invZoom;
                const u16 baseOrder = m_Renderer->AllocateOrderRange(4);
                DrawOutlineClipped(*m_Renderer, worldRect, thickness,
                                   selected ? selectedColor : normalColor, false, gs::Rect{},
                                   baseOrder);
            }
            m_Renderer->EndScene();
            continue;
        }
        std::vector<gs::Entity*> overlayEntities;
        CollectOverlayEntities(*rootEntity, tree, true, overlayEntities);
        if (overlayEntities.empty()) {
            continue;
        }
        const float scale = root->runtimeScale > 0.0001f ? root->runtimeScale : 1.0f;
        const gs::Camera2D camera = gs::gui::MakeCanvasCamera(viewport, scale);
        m_Renderer->BeginScene(camera);
        for (gs::Entity* entity : overlayEntities) {
            const auto* layout = entity->Get<gs::gui::UILayout>();
            if (layout == nullptr) {
                continue;
            }
            const bool selected = !selectedId.IsNull() && entity->id == selectedId;
            const float thickness = (selected ? kSelectionOutlineThicknessPx : 1.0f) / scale;
            const u16 baseOrder = m_Renderer->AllocateOrderRange(4);
            DrawOutlineClipped(*m_Renderer, layout->worldRect, thickness,
                               selected ? selectedColor : normalColor, layout->hasClip,
                               layout->clipRect, baseOrder);
        }
        m_Renderer->EndScene();
    }
}

void SceneViewPanel::Draw(EditorContext& ctx) {
    m_LastImageHovered = false;
    m_ImageRectValid = false;
    if (!ctx.showSceneView) {
        return; // 面板隐藏（视图菜单/右上角关闭）：不提交窗口，停靠页随之隐藏
    }
    if (!ImGui::Begin(kSceneViewWindow, &ctx.showSceneView, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    if (ctx.scene == nullptr) {
        ImGui::TextDisabled("没有打开的场景");
        ImGui::End();
        return;
    }

    // 播放控制条（M3.7）：按钮可用性直接由 PlayModeController 状态决定。
    ImGui::BeginDisabled(ctx.play.IsRunning());
    if (ImGui::SmallButton("播放")) {
        if (!PlayStart(ctx)) {
            ctx.statusError = "进入播放失败（详见控制台日志）";
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!ctx.play.IsPlaying());
    if (ImGui::SmallButton("暂停")) {
        PlayPause(ctx);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!ctx.play.IsPaused());
    if (ImGui::SmallButton("继续")) {
        PlayResume(ctx);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!ctx.play.CanStep());
    if (ImGui::SmallButton("单步")) {
        PlayStep(ctx);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!ctx.play.IsRunning());
    if (ImGui::SmallButton("停止")) {
        PlayStop(ctx);
    }
    ImGui::EndDisabled();
    if (ctx.play.IsPlaying()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4{1.0f, 0.68f, 0.25f, 1.0f}, "● 播放中");
    } else if (ctx.play.IsPaused()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4{0.95f, 0.86f, 0.45f, 1.0f}, "II 已暂停");
    }
    ImGui::SameLine();
    const bool is3D = (m_ViewMode == ViewMode::ThreeD);
    // 激活态用橙色高亮（ImGui 默认按钮本身就是亮蓝，再压深蓝反而分不清哪个是激活项）。
    const ImVec4 activeModeColor{0.86f, 0.50f, 0.14f, 1.0f};
    if (!is3D) {
        ImGui::PushStyleColor(ImGuiCol_Button, activeModeColor);
    }
    if (ImGui::SmallButton("2D")) {
        SetViewMode(ViewMode::TwoD);
    }
    if (!is3D) {
        ImGui::PopStyleColor();
    }
    ImGui::SameLine();
    if (is3D) {
        ImGui::PushStyleColor(ImGuiCol_Button, activeModeColor);
    }
    if (ImGui::SmallButton("3D")) {
        SetViewMode(ViewMode::ThreeD);
    }
    if (is3D) {
        ImGui::PopStyleColor();
    }
    ImGui::SameLine();
    {
        // M9.8：与 ctx.physicsWireframeVisible 及控制台 physics.toggle 共用同一开关。
        const bool wireframe = ctx.physicsWireframeVisible;
        if (wireframe) {
            ImGui::PushStyleColor(ImGuiCol_Button, activeModeColor);
        }
        if (ImGui::SmallButton("物理线框")) {
            TogglePhysicsWireframe(ctx);
        }
        if (wireframe) {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("切换物理碰撞体/角色探测线框（与控制台 physics.toggle 同步）");
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("重置视角")) {
        ResetView();
    }
    // 对齐视角（M14，Unity「Align View to Selected」口径）：优先选中实体上的 Camera 组件，
    // 否则退回场景活动相机（Camera::FindActive）。只改面板视角参数，不写场景数据。
    if (ctx.scene != nullptr && !ctx.play.IsRunning()) {
        gs::Entity* alignTarget = nullptr;
        if (gs::Entity* selected = ctx.scene->Find(ctx.selection.Primary());
            selected != nullptr && selected->Get<gs::Camera>() != nullptr) {
            alignTarget = selected;
        }
        if (alignTarget == nullptr) {
            alignTarget = gs::Camera::FindActive(*ctx.scene);
        }
        if (alignTarget != nullptr) {
            ImGui::SameLine();
            if (ImGui::SmallButton("对齐相机")) {
                const glm::mat4 world = alignTarget->transform.WorldMatrix();
                const auto* camera = alignTarget->Get<gs::Camera>();
                if (is3D) {
                    const glm::vec3 position{world[3].x, world[3].y, world[3].z};
                    glm::vec3 forward{-world[2].x, -world[2].y, -world[2].z};
                    const float forwardLength = glm::length(forward);
                    if (forwardLength > 1.0e-6f) {
                        forward /= forwardLength;
                        const float distance = 5.0f;
                        m_OrbitTarget = position + forward * distance;
                        m_OrbitDistance = distance;
                        const glm::vec3 towardCamera = -forward; // 从 target 指向相机
                        m_OrbitYaw = std::atan2(towardCamera.x, towardCamera.z);
                        m_OrbitPitch = std::asin(std::clamp(towardCamera.y, -1.0f, 1.0f));
                        m_FollowOrigin = false;
                        GS_LOG_INFO("场景视图: 3D 视角已对齐相机 '{}'", alignTarget->name);
                    }
                } else {
                    m_Camera.SetPosition({world[3].x, world[3].y});
                    if (camera != nullptr &&
                        camera->projection == gs::Camera::Projection::Orthographic &&
                        camera->orthoSize > 0.001f) {
                        const float targetZoom =
                            static_cast<float>(std::max(m_FramebufferHeight, 1)) * 0.5f /
                            camera->orthoSize;
                        m_Camera.SetZoom(std::clamp(targetZoom, kMinZoom, kMaxZoom));
                    }
                    m_FollowOrigin = false;
                    GS_LOG_INFO("场景视图: 2D 视角已对齐相机 '{}'", alignTarget->name);
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("把场景视角对齐到选中（或活动）Camera 组件；不改场景数据");
            }
        }
    }
    ImGui::SameLine();
    if (is3D) {
        ImGui::TextDisabled("右键+WASD/QE 飞行 · Alt+左键 环绕 · 中键 平移 · 滚轮 缩放 · F 聚焦");
    } else {
        ImGui::TextDisabled("中键/右键/Alt+左键 平移 · 滚轮 缩放 · F 聚焦");
    }

    // ---- 变换手柄工具行（M14，Unity 场景视图工具栏口径）----
    {
        gs::Entity* toolSel =
            ctx.scene != nullptr ? ctx.scene->Find(ctx.selection.Primary()) : nullptr;
        const bool terrainSelected = toolSel != nullptr && toolSel->Get<gs::Terrain>() != nullptr;
        const auto toolButton = [&](const char* label, SceneGizmo::Operation operation,
                                    const char* tip, bool disabledByTerrain = false) {
            const SceneGizmo::Operation shownOp =
                terrainSelected ? SceneGizmo::Operation::Translate : m_Gizmo.GetOperation();
            const bool active = shownOp == operation;
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, activeModeColor);
            }
            if (disabledByTerrain && terrainSelected) {
                ImGui::BeginDisabled();
            }
            if (ImGui::SmallButton(label)) {
                m_Gizmo.SetOperation(operation);
            }
            if (disabledByTerrain && terrainSelected) {
                ImGui::EndDisabled();
            }
            if (active) {
                ImGui::PopStyleColor();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                if (disabledByTerrain && terrainSelected) {
                    ImGui::SetTooltip("地形实体仅支持平移（吸附 16 m 网格），旋转/缩放已锁定");
                } else {
                    ImGui::SetTooltip("%s", tip);
                }
            }
            ImGui::SameLine();
        };
        toolButton("移动 (W)", SceneGizmo::Operation::Translate,
                   "移动手柄：拖轴 / 平面移动选中实体");
        toolButton("旋转 (E)", SceneGizmo::Operation::Rotate, "旋转手柄：拖圆环旋转选中实体",
                   true);
        toolButton("缩放 (R)", SceneGizmo::Operation::Scale, "缩放手柄：拖轴 / 中心缩放选中实体",
                   true);
        const bool localSpace = m_Gizmo.IsLocalSpace();
        if (localSpace) {
            ImGui::PushStyleColor(ImGuiCol_Button, activeModeColor);
        }
        if (ImGui::SmallButton(localSpace ? "局部" : "世界")) {
            m_Gizmo.SetLocalSpace(!localSpace);
        }
        if (localSpace) {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("手柄坐标系：局部（实体自身轴）/ 世界（世界轴）");
        }
        ImGui::SameLine();
        bool snap = m_Gizmo.IsSnapEnabled();
        if (ImGui::Checkbox("吸附", &snap)) {
            m_Gizmo.SetSnapEnabled(snap);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(terrainSelected
                                  ? "地形实体强制吸附 16 m 网格（gridOffset）"
                                  : (is3D ? "吸附步进：移动 0.25 / 旋转 15° / 缩放 0.1"
                                          : "吸附步进：移动 16 / 旋转 15° / 缩放 0.1"));
        }
        ImGui::SameLine();
        ImGui::TextDisabled("选中实体后拖动手柄 · W/E/R 切换 · 一次拖拽 = 一步撤销");
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x < 1.0f || avail.y < 1.0f) {
        // 面板被折叠或拖到极窄：下一帧跳过离屏渲染，避免 0 尺寸
        m_PendingWidth = 0;
        m_PendingHeight = 0;
        ImGui::End();
        return;
    }
    // 记录给下一帧 RenderScene 用（FBO 尺寸跟随面板内容区，延迟一帧）
    m_PendingWidth = static_cast<int>(avail.x);
    m_PendingHeight = static_cast<int>(avail.y);

    if (m_Framebuffer == nullptr || !m_Framebuffer->IsValid() ||
        m_FramebufferWidth <= 0 || m_FramebufferHeight <= 0) {
        ImGui::TextDisabled("场景视图首帧尚未渲染（或离屏目标创建失败）");
        ImGui::End();
        return;
    }

    const ImVec2 imageMin = ImGui::GetCursorScreenPos();
    // 离屏颜色纹理的 V 原点：GL 在左下（需要翻 V 才能对齐 ImGui 左上原点），
    // Vulkan 在上左（与 ImGui 一致，不翻）；按当前后端选择采样 UV。
    const ImVec2 uv0 = gs::ActiveApi() == gs::GraphicsApi::Vulkan ? ImVec2(0.0f, 0.0f)
                                                                   : ImVec2(0.0f, 1.0f);
    const ImVec2 uv1 = gs::ActiveApi() == gs::GraphicsApi::Vulkan ? ImVec2(1.0f, 1.0f)
                                                                   : ImVec2(1.0f, 0.0f);
    ImGui::Image(ImGuiBackend::ToTexture(m_Framebuffer->ColorAttachment()), avail, uv0, uv1);
    const bool hovered = ImGui::IsItemHovered();
    // 记录本帧图像矩形，供下一帧 OnEvent 把鼠标换算到 UI 视口像素并路由给 UISystem。
    m_ImageScreenMin = glm::vec2{imageMin.x, imageMin.y};
    m_ImageScreenSize = glm::vec2{avail.x, avail.y};
    m_ImageRectValid = true;
    m_LastImageHovered = hovered;

    // ---- 场景相机 Gizmos（M14，Unity 风格）：Camera 实体图标 + 选中视锥 / 正交视口框 ----
    // 必须在变换手柄之前画（同一 ImDrawList 后画者在上）：手柄永远压住相机图标。
    // 视锥跟随选中相机实体：本帧手柄改写 Transform 后下一帧 WorldMatrix() 惰性重算即生效。
    {
        ImDrawList* overlay = ImGui::GetWindowDrawList();
        overlay->PushClipRect(imageMin, ImVec2{imageMin.x + avail.x, imageMin.y + avail.y}, true);
        DrawSceneCameraGizmos(overlay, *ctx.scene, ctx.selection.Primary(), is3D, m_Camera,
                              m_Camera3D, m_FramebufferWidth, m_FramebufferHeight, imageMin, avail);
        DrawOrientationGizmo(overlay, is3D, m_Camera3D, imageMin, avail);
        overlay->PopClipRect();
    }

    // ---- 相机交互（仅鼠标悬停在图像上时生效）----
    ImGuiIO& io = ImGui::GetIO();

    // 显示尺寸（avail）与当前 FBO 尺寸可能差一帧（面板刚改大小时 FBO 尚未重建），
    // 坐标换算按比例缩放，保证缩放锚点与拾取位置准确。
    const float scaleX = static_cast<float>(m_FramebufferWidth) / avail.x;
    const float scaleY = static_cast<float>(m_FramebufferHeight) / avail.y;
    const auto toFramebuffer = [&](const ImVec2& screenPos) -> glm::vec2 {
        return glm::vec2{(screenPos.x - imageMin.x) * scaleX, (screenPos.y - imageMin.y) * scaleY};
    };

    // ---- 变换手柄快捷键（M14，Unity 口径 W/E/R；仅编辑态且鼠标在图像上时生效）----
    const bool editable = ctx.IsEditable();
    gs::Entity* selectedTool =
        ctx.scene != nullptr ? ctx.scene->Find(ctx.selection.Primary()) : nullptr;
    const bool terrainSelected = selectedTool != nullptr && selectedTool->Get<gs::Terrain>() != nullptr;
    // ---- M17.3/R2.4 地形编辑笔刷（3D 组件模式）：更新 hover/覆盖/状态机，按下左键开始一笔 ----
    const bool componentTerrain =
        ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode();
    const bool terrainEditActive = editable && componentTerrain && ctx.terrainEdit.IsEnabled();
    const bool terrainBrushMode = terrainEditActive && is3D;
    if (ctx.terrainEdit.IsEnabled() || ctx.terrainEdit.IsStroking()) {
        TerrainEditInput terrainInput;
        terrainInput.dt = io.DeltaTime;
        terrainInput.worldMode = componentTerrain;
        terrainInput.editable = editable;
        terrainInput.view3D = is3D;
        terrainInput.pointerInView = hovered;
        terrainInput.primaryPressed = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        terrainInput.primaryDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        terrainInput.altHeld = io.KeyAlt;
        if (hovered && is3D) {
            const glm::vec2 mouseFb = toFramebuffer(io.MousePos);
            glm::vec3 rayOrigin{0.0f};
            glm::vec3 rayDir{0.0f, 0.0f, -1.0f};
            if (MakeCameraRay(m_Camera3D, mouseFb,
                              gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight}, rayOrigin,
                              rayDir)) {
                terrainInput.hasRay = true;
                terrainInput.rayOrigin = rayOrigin;
                terrainInput.rayDir = rayDir;
            }
        }
        if (ctx.terrainEdit.IsEnabled() && is3D &&
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            if (componentTerrain) {
                ctx.terrainEdit.CancelStroke(ctx.terrainSystem.get());
            } else {
                ctx.terrainEdit.CancelStroke(ctx.worldHost.get(), ctx.terrainSystem.get());
            }
        }
        if (componentTerrain) {
            ctx.terrainEdit.Update(ctx.terrainSystem.get(), &ctx.undo, terrainInput);
        } else {
            ctx.terrainEdit.Update(ctx.worldHost.get(), ctx.terrainSystem.get(), &ctx.undo,
                                   terrainInput);
        }
    }
    // 右键飞行中 W/E/Q/A/S/D 属于飞行按键，不能再抢去切换手柄工具（Unity 同样口径）。
    if (editable && hovered && !terrainBrushMode && !m_LookDragging && !io.WantTextInput &&
        !io.KeyCtrl && !io.KeyAlt) {
        if (ImGui::IsKeyPressed(ImGuiKey_W, false)) {
            m_Gizmo.SetOperation(SceneGizmo::Operation::Translate);
        }
        if (!terrainSelected && ImGui::IsKeyPressed(ImGuiKey_E, false)) {
            m_Gizmo.SetOperation(SceneGizmo::Operation::Rotate);
        }
        if (!terrainSelected && ImGui::IsKeyPressed(ImGuiKey_R, false)) {
            m_Gizmo.SetOperation(SceneGizmo::Operation::Scale);
        }
    }

    // ---- 变换手柄（M14，ImGuizmo）：选中实体（UI 布局实体除外）时叠加移动/旋转/缩放手柄 ----
    // 在相机交互与拾取之前调用：手柄悬停/拖动时让出相机操作与拾取（gizmoBusy）。
    // 拖拽结束（IsUsing 变 false 且变换有变）入一条 TransformCommand = 一步撤销。
    SceneGizmo::Result gizmoResult;
    {
        gs::Entity* selected = editable ? ctx.scene->Find(ctx.selection.Primary()) : nullptr;
        gs::Entity* gizmoTarget =
            (selected != nullptr && !selected->Has<gs::gui::UILayout>() && !terrainBrushMode)
                ? selected
                : nullptr;
        if (gizmoTarget != nullptr) {
            SceneGizmo::Frame frame;
            frame.rectMin = glm::vec2{imageMin.x, imageMin.y};
            frame.rectSize = glm::vec2{avail.x, avail.y};
            frame.twoD = !is3D;
            frame.orthographic = !is3D;
            frame.snapEnabled = m_Gizmo.IsSnapEnabled();
            frame.terrainTranslateOnly = gizmoTarget->Get<gs::Terrain>() != nullptr;
            frame.allowInput = !terrainBrushMode && !io.KeyAlt && !m_LookDragging && !m_Panning &&
                               !m_OrbitDragging && !m_ThreeDPanning;
            if (is3D) {
                frame.view = m_Camera3D.GetView();
                frame.projection = m_Camera3D.GetProjection();
            } else {
                SceneGizmo::Build2DMatrices(m_Camera.Position(), m_Camera.Zoom(),
                                            m_FramebufferWidth, m_FramebufferHeight, frame.view,
                                            frame.projection);
            }
            gizmoResult = m_Gizmo.Update(gizmoTarget, editable, frame);
            if (gizmoResult.dragEnded) {
                if (gizmoResult.terrainMove) {
                    // gridOffset 变化由 TerrainSystem::Update 自动检测并重建 chunk。
                    ctx.undo.Push(std::make_unique<TerrainMoveCommand>(
                        *ctx.scene, gizmoResult.entity, gizmoResult.beforeOffset,
                        gizmoResult.afterOffset, "移动地形"));
                    GS_LOG_INFO("编辑器: 地形平移 '{}' gridOffset=({}, {})", gizmoTarget->name,
                                gizmoResult.afterOffset.x, gizmoResult.afterOffset.y);
                } else {
                    ctx.undo.Push(std::make_unique<TransformCommand>(
                        *ctx.scene, gizmoResult.entity, gizmoResult.before, gizmoResult.after,
                        gizmoResult.commandName));
                    const glm::vec3 position = gizmoTarget->transform.GetLocalPosition();
                    GS_LOG_INFO("编辑器: 手柄{} '{}' 位置=({:.2f}, {:.2f}, {:.2f})",
                                gizmoResult.commandName, gizmoTarget->name, position.x,
                                position.y, position.z);
                }
            }
        } else {
            m_Gizmo.CancelDrag(ctx.scene); // 选中失效 / 切到 UI 实体 / 开始播放：放弃未完成拖动
        }
    }
    const bool gizmoBusy = gizmoResult.hovered || gizmoResult.usingNow;

    const bool uiOwnsWheel =
        ctx.play.IsPlaying() && gs::gui::UISystem::IsPointerOverUI();
    const bool uiCapturesPlayPointer =
        ctx.play.IsPlaying() &&
        (gs::gui::UISystem::IsPointerOverUI() || gs::gui::UISystem::HasPointerCapture());
    if (!is3D) {
        // ---- 2D 场景相机（M14 起补右键，Unity 2D 视图习惯）：中键 / 右键 / Alt+左键平移、
        // 滚轮以光标为锚缩放。手柄悬停/拖动时让出（gizmoBusy）。
        // 平移：按住拖动（开始于图像内后，拖出面板也继续跟手）
        const bool panButtonDown = ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
                                   ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                                   (io.KeyAlt && ImGui::IsMouseDown(ImGuiMouseButton_Left));
        if (hovered && panButtonDown && !gizmoBusy && !uiCapturesPlayPointer) {
            m_Panning = true;
        }
        if (!panButtonDown) {
            m_Panning = false;
        }
        if (m_Panning) {
            const glm::vec2 delta{io.MouseDelta.x * scaleX, io.MouseDelta.y * scaleY};
            if (delta.x != 0.0f || delta.y != 0.0f) {
                // 画面跟着手走：相机朝鼠标移动的反方向走同样的世界距离（屏幕位移 / zoom）。
                m_Camera.SetPosition(m_Camera.Position() - delta / m_Camera.Zoom());
                m_FollowOrigin = false;
            }
        }

        if (hovered && io.MouseWheel != 0.0f && !uiOwnsWheel) {
            // 以鼠标下的世界点为锚缩放：先记缩放前该点的世界坐标，改 zoom 后再把
            // 相机平移回"该世界点仍落在鼠标下"的位置。
            const glm::vec2 local = toFramebuffer(io.MousePos);
            const glm::vec2 before = m_Camera.ScreenToWorld(local);
            const float zoom =
                std::clamp(m_Camera.Zoom() * std::pow(1.1f, io.MouseWheel), kMinZoom, kMaxZoom);
            m_Camera.SetZoom(zoom);
            const glm::vec2 after = m_Camera.ScreenToWorld(local);
            m_Camera.SetPosition(m_Camera.Position() + (before - after));
            m_FollowOrigin = false;
        }
    } else if (!m_UsingSceneCamera) {
        // ---- 3D 场景相机（M14，Unity 口径）：Alt+左键 环绕 · 右键 环视 + WASD/QE 飞行
        // （Shift 加速、滚轮调飞行速度）· 中键 平移 · 滚轮 缩放。编辑态不使用场景相机位姿，
        // 轨道/飞行参数只存在面板里、不落盘。手柄悬停/拖动时让出（gizmoBusy）。
        // Alt+左键：环绕（拖动方向跟随"抓住物体转动"的直觉：右拖物体右转、下拖露出顶面）。
        const bool orbitButtonDown =
            io.KeyAlt && ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (hovered && orbitButtonDown && !gizmoBusy && !uiCapturesPlayPointer) {
            m_OrbitDragging = true;
        }
        if (!orbitButtonDown) {
            m_OrbitDragging = false;
        }
        if (m_OrbitDragging) {
            m_OrbitYaw -= io.MouseDelta.x * 0.01f;
            m_OrbitPitch =
                std::clamp(m_OrbitPitch + io.MouseDelta.y * 0.01f, -1.45f, 1.45f);
            m_FollowOrigin = false;
        }

        // 右键：环视（鼠标位移转视角）+ 飞行（WASD 前后/左右、Q/E 升降、Shift ×3 加速）；
        // 按住右键时滚轮调飞行速度（Unity 的 Camera Speed），松开右键滚轮才缩放距离。
        const bool lookButtonDown = ImGui::IsMouseDown(ImGuiMouseButton_Right) && !io.KeyAlt;
        if (hovered && lookButtonDown && !gizmoBusy && !m_ThreeDPanning &&
            !uiCapturesPlayPointer) {
            m_LookDragging = true;
        }
        if (!lookButtonDown) {
            m_LookDragging = false;
        }
        if (m_LookDragging) {
            m_OrbitYaw -= io.MouseDelta.x * 0.0035f;
            m_OrbitPitch =
                std::clamp(m_OrbitPitch + io.MouseDelta.y * 0.0035f, -1.45f, 1.45f);
            if (!io.WantTextInput) {
                const glm::vec3 position = ComputeOrbitPosition();
                const glm::vec3 forward = glm::normalize(m_OrbitTarget - position);
                const glm::vec3 right =
                    glm::normalize(glm::cross(forward, glm::vec3{0.0f, 1.0f, 0.0f}));
                const glm::vec3 up = glm::cross(right, forward);
                glm::vec3 direction{0.0f, 0.0f, 0.0f};
                if (ImGui::IsKeyDown(ImGuiKey_W)) {
                    direction += forward;
                }
                if (ImGui::IsKeyDown(ImGuiKey_S)) {
                    direction -= forward;
                }
                if (ImGui::IsKeyDown(ImGuiKey_D)) {
                    direction += right;
                }
                if (ImGui::IsKeyDown(ImGuiKey_A)) {
                    direction -= right;
                }
                if (ImGui::IsKeyDown(ImGuiKey_E)) {
                    direction += up;
                }
                if (ImGui::IsKeyDown(ImGuiKey_Q)) {
                    direction -= up;
                }
                const float length = glm::length(direction);
                if (length > 1.0e-5f) {
                    const float boost = io.KeyShift ? 3.0f : 1.0f;
                    // 相机与轨道目标一起平移：位置 = target + dir·distance，target 动即相机动。
                    m_OrbitTarget += direction / length * (m_FlySpeed * boost * io.DeltaTime);
                }
            }
            if (io.MouseWheel != 0.0f) {
                m_FlySpeed =
                    std::clamp(m_FlySpeed * std::pow(1.15f, io.MouseWheel), 0.5f, 100.0f);
            }
            m_FollowOrigin = false;
        }

        // 中键：平移目标点（沿相机 right/up 平面按目标深度处像素→世界比例移动）。
        const bool pan3DButtonDown = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        if (hovered && pan3DButtonDown && !gizmoBusy && !m_LookDragging &&
            !uiCapturesPlayPointer) {
            m_ThreeDPanning = true;
        }
        if (!pan3DButtonDown) {
            m_ThreeDPanning = false;
        }
        if (m_ThreeDPanning) {
            const glm::vec3 position = ComputeOrbitPosition();
            const glm::vec3 forward = glm::normalize(m_OrbitTarget - position);
            const glm::vec3 right =
                glm::normalize(glm::cross(forward, glm::vec3{0.0f, 1.0f, 0.0f}));
            const glm::vec3 up = glm::cross(right, forward);
            // 透视投影：目标深度 D 处屏幕 1 像素 ≈ 2·D·tan(fov/2) / 视口高 世界单位。
            const float worldPerPixel =
                2.0f * m_OrbitDistance *
                std::tan(glm::radians(m_SceneCameraSettings.fovDegrees * 0.5f)) /
                std::max(1.0f, avail.y);
            const float dx = io.MouseDelta.x * scaleX * worldPerPixel;
            const float dy = io.MouseDelta.y * scaleY * worldPerPixel;
            // 画面跟着手走：目标点反向于屏幕位移移动，场景看起来跟着鼠标走。
            m_OrbitTarget += -right * dx + up * dy;
            m_FollowOrigin = false;
        }

        if (hovered && io.MouseWheel != 0.0f && !uiOwnsWheel && !m_LookDragging) {
            m_OrbitDistance =
                std::clamp(m_OrbitDistance * std::pow(0.9f, io.MouseWheel), 0.4f,
                           m_SceneCameraSettings.orbitMaxDistance);
            m_FollowOrigin = false;
        }
    }

    // 全局快捷键 F（动作表 → requestFocusSelection）：相机聚焦到选中实体。
    if (ctx.requestFocusSelection) {
        ctx.requestFocusSelection = false;
        if (gs::Entity* selected = ctx.scene->Find(ctx.selection.Primary())) {
            if (is3D) {
                // 3D 视图：所有实体（网格 / 相机 / 灯光…）取完整世界 xyz；2D 视图取世界 xy 平面。
                m_OrbitTarget = is3D ? selected->transform.WorldPosition3D()
                                     : glm::vec3{selected->transform.WorldPosition().x,
                                                 selected->transform.WorldPosition().y, 0.0f};
            } else {
                m_Camera.SetPosition(selected->transform.WorldPosition());
                m_FollowOrigin = false;
            }
        }
    }

    // 发布当前缩放到上下文：状态栏显示「缩放 200%」用（M4.3）。
    ctx.sceneViewZoom = m_Camera.Zoom();

    // ---- 拾取与拖动（M3.6 世界实体 / M3 UI 布局，仅编辑态）----
    // 编辑态先做精确 UI 拾取：命中 UI 实体后只选中/拖动 UILayout.offset，不再穿透到世界。
    // UI 拖动中：offset 按光标位移换算为 UI 单位实时写入；松开时一条 ComponentFieldCommand。
    // 世界拖动中：local = inverse(parentWorld) * (起点世界坐标 + 光标世界位移)；
    // 松开：位置真的变了才入栈一条 TransformCommand（整次拖拽 = 一条撤销）。
    // （editable 已在手柄段定义；手柄拖动中不进入这里的自由拖动/拾取。）
    if (m_DraggingUILayout) {
        gs::Entity* dragged = ctx.scene->Find(m_DragUIEntity);
        if (dragged == nullptr || !editable || dragged->Get<gs::gui::UILayout>() == nullptr) {
            m_DraggingUILayout = false;
            m_DragUIEntity = EntityId{};
            m_DragUILayout3D = false;
            m_DragUICanvasRoot = EntityId{};
            m_DragUILayoutBefore = nlohmann::json::object();
        } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            auto* layout = dragged->Get<gs::gui::UILayout>();
            const glm::vec2 mouseFb = toFramebuffer(io.MousePos);
            const float scale = m_DragUILayoutScale > 0.0001f ? m_DragUILayoutScale : 1.0f;
            glm::vec2 deltaUi = (mouseFb - m_DragUIStartPointerFb) / scale;
            if (m_DragUILayout3D) {
                gs::Entity* canvasRoot = ctx.scene->Find(m_DragUICanvasRoot);
                glm::vec2 curUi{0.0f, 0.0f};
                gs::gui::UiWorldPointerSource source;
                source.camera3d = &m_Camera3D;
                if (canvasRoot != nullptr &&
                    gs::gui::ResolveCanvasPointerUI(*canvasRoot, mouseFb, source, curUi)) {
                    deltaUi = curUi - m_DragUIStartUiPoint;
                } else {
                    deltaUi = glm::vec2{0.0f, 0.0f};
                }
            }
            const glm::vec2 amin = gs::gui::NormalizedAnchorMin(layout->anchorMin, layout->anchorMax);
            const glm::vec2 amax = gs::gui::NormalizedAnchorMax(layout->anchorMin, layout->anchorMax);
            glm::vec4 nextOffset = m_DragUILayoutStartOffset;
            nextOffset.x = m_DragUILayoutStartOffset.x + deltaUi.x;
            nextOffset.y = m_DragUILayoutStartOffset.y + deltaUi.y;
            if (amin.x != amax.x) {
                nextOffset.z = m_DragUILayoutStartOffset.z - deltaUi.x; // 拉伸轴：改左缩进同时反向改右缩进
            }
            if (amin.y != amax.y) {
                nextOffset.w = m_DragUILayoutStartOffset.w - deltaUi.y;
            }
            layout->offset = nextOffset;
        } else {
            auto* layout = dragged->Get<gs::gui::UILayout>();
            nlohmann::json after = nlohmann::json::object();
            layout->ToJson(after);
            if (after != m_DragUILayoutBefore) {
                ctx.undo.Push(std::make_unique<ComponentFieldCommand>(
                    *ctx.scene, &ctx.engine.resources, m_DragUIEntity, "UILayout",
                    m_DragUILayoutBefore, after, "拖动 UI 布局"));
                GS_LOG_INFO("编辑器: 拖动 UI '{}' 偏移=({:.1f}, {:.1f}, {:.1f}, {:.1f})",
                            dragged->name, layout->offset.x, layout->offset.y, layout->offset.z,
                            layout->offset.w);
            }
            m_DraggingUILayout = false;
            m_DragUIEntity = EntityId{};
            m_DragUILayout3D = false;
            m_DragUICanvasRoot = EntityId{};
            m_DragUILayoutBefore = nlohmann::json::object();
        }
    } else if (m_DraggingEntity) {
        gs::Entity* dragged = ctx.scene->Find(m_DragEntity);
        if (dragged == nullptr || !editable) {
            // 播放/删除/重载让拖动目标失效：放弃本次拖动（不再提交）
            m_DraggingEntity = false;
            m_DragEntity = EntityId{};
        } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const glm::vec2 mouseWorld = m_Camera.ScreenToWorld(toFramebuffer(io.MousePos));
            const glm::vec2 targetWorld = m_DragStartWorldPos + (mouseWorld - m_DragStartWorld);
            glm::vec2 localXY = targetWorld;
            if (gs::Transform* parent = dragged->transform.GetParent(); parent != nullptr) {
                const glm::mat4 inverseParent = glm::inverse(parent->WorldMatrix());
                const glm::vec4 localPoint =
                    inverseParent * glm::vec4{targetWorld.x, targetWorld.y, 0.0f, 1.0f};
                localXY = glm::vec2{localPoint.x, localPoint.y};
            }
            // 2D 视图拖动只改 xy，保留实体原有 z（避免把有高度偏移的对象拖回 z=0）。
            dragged->transform.SetLocalPosition(
                glm::vec3{localXY.x, localXY.y, dragged->transform.GetLocalPosition().z});
        } else {
            const TransformValues after = TransformValues::Capture(dragged->transform);
            if (after != m_DragBefore) {
                ctx.undo.Push(std::make_unique<TransformCommand>(*ctx.scene, m_DragEntity,
                                                                 m_DragBefore, after, "拖动实体"));
            }
            m_DraggingEntity = false;
            m_DragEntity = EntityId{};
        }
    } else if (editable && hovered && !terrainBrushMode && !io.KeyAlt && !m_ThreeDPanning &&
               !m_OrbitDragging && !m_LookDragging && !gizmoBusy &&
               ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const glm::vec2 mouseFb = toFramebuffer(io.MousePos);
        // 统一拾取收口：UI → 3D（仅 3D 视图）→ 2D（仅 2D 视图）。
        const PickAtResult pick =
            PickEntityAt(*ctx.scene, mouseFb, is3D, m_Camera, m_Camera3D,
                         gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
        if (!pick.uiEntity.IsNull()) {
            ctx.selection.Select(pick.uiEntity);
            gs::Entity* pickedUI = ctx.scene->Find(pick.uiEntity);
            if (pickedUI != nullptr) {
                auto* rootComp = pickedUI->Get<gs::gui::UIRoot>();
                const bool worldRoot =
                    rootComp != nullptr &&
                    rootComp->renderMode == gs::gui::UIRootRenderMode::WorldSpace;
                if (worldRoot) {
                    // 世界画布根：拖动移动其 Transform（世界摆放），不改 UILayout.offset。
                    m_DraggingEntity = true;
                    m_DragEntity = pick.uiEntity;
                    m_DragStartWorld = m_Camera.ScreenToWorld(mouseFb);
                    m_DragStartWorldPos = pickedUI->transform.WorldPosition();
                    m_DragBefore = TransformValues::Capture(pickedUI->transform);
                    GS_LOG_INFO("编辑器: 开始拖动世界 UI 画布 '{}'", pickedUI->name);
                } else {
                    auto* layout = pickedUI->Get<gs::gui::UILayout>();
                    if (layout != nullptr && !layout->layoutControlled) {
                        m_DraggingUILayout = true;
                        m_DragUIEntity = pick.uiEntity;
                        m_DragUIStartPointerFb = mouseFb;
                        m_DragUILayoutScale =
                            layout->rootScale > 0.0001f ? layout->rootScale : 1.0f;
                        m_DragUILayoutStartOffset = layout->offset;
                        m_DragUILayout3D = false;
                        m_DragUICanvasRoot = EntityId{};
                        m_DragUIStartUiPoint = glm::vec2{0.0f, 0.0f};
                        if (is3D || gs::gui::HasUiSsCamera2DPreview()) {
                            if (gs::Entity* canvasRoot = FindCanvasRootEntity(*ctx.scene, *pickedUI);
                                canvasRoot != nullptr) {
                                const auto* canvasRootComp = canvasRoot->Get<gs::gui::UIRoot>();
                                const bool ss2DPreview =
                                    canvasRootComp != nullptr &&
                                    canvasRootComp->renderMode ==
                                        gs::gui::UIRootRenderMode::ScreenSpaceCamera &&
                                    gs::gui::HasUiSsCamera2DPreview();
                                const bool useCanvasPointer =
                                    canvasRootComp != nullptr &&
                                    (is3D ? canvasRootComp->canvasWorldValid : ss2DPreview);
                                glm::vec2 startUi{0.0f, 0.0f};
                                gs::gui::UiWorldPointerSource source;
                                source.camera3d = &m_Camera3D;
                                if (useCanvasPointer &&
                                    gs::gui::ResolveCanvasPointerUI(*canvasRoot, mouseFb, source,
                                                                   startUi)) {
                                    m_DragUILayout3D = true;
                                    m_DragUICanvasRoot = canvasRoot->id;
                                    m_DragUIStartUiPoint = startUi;
                                }
                            }
                        }
                        m_DragUILayoutBefore = nlohmann::json::object();
                        layout->ToJson(m_DragUILayoutBefore);
                        GS_LOG_INFO("编辑器: 开始拖动 UI 布局 '{}'", pickedUI->name);
                    }
                }
            }
        } else if (pick.worldEntity != nullptr) {
            ctx.selection.Select(pick.worldEntity->id);
            if (!is3D) {
                // 2D 视图：沿世界 xy 平面拖动（3D 视图只选中，移动靠 Inspector 位置字段；
                // 3D 拖拽/手柄属扩展位）。
                m_DraggingEntity = true;
                m_DragEntity = pick.worldEntity->id;
                m_DragStartWorld = m_Camera.ScreenToWorld(mouseFb);
                m_DragStartWorldPos = pick.worldEntity->transform.WorldPosition();
                m_DragBefore = TransformValues::Capture(pick.worldEntity->transform);
            }
        } else {
            ctx.selection.Clear();
        }
    }

    // 左上角叠加相机状态：2D 显示缩放/相机中心；3D 显示轨道目标/距离或场景相机名；
    // 3D 视图第二行常驻已知限制提示（2D 精灵与 3D 网格分遍绘制、不共享深度）。
    std::string overlay;
    std::string overlayHint;
    if (is3D) {
        if (m_UsingSceneCamera) {
            overlay = std::format("3D 场景相机 '{}'  离屏 {}x{}", m_ActiveCameraName,
                                  m_FramebufferWidth, m_FramebufferHeight);
        } else {
            overlay = std::format(
                "3D 轨道  目标 ({:.1f}, {:.1f}, {:.1f})  距离 {:.1f}  飞行速度 {:.1f}  离屏 {}x{}",
                m_OrbitTarget.x, m_OrbitTarget.y, m_OrbitTarget.z, m_OrbitDistance, m_FlySpeed,
                m_FramebufferWidth, m_FramebufferHeight);
        }
        overlayHint = "2D 精灵恒在 3D 之上（分遍绘制、不共享深度，已知限制）";
    } else {
        overlay = std::format("缩放 {:.0f}%  相机 ({:.1f}, {:.1f})  离屏 {}x{}",
                              m_Camera.Zoom() * 100.0f, m_Camera.Position().x,
                              m_Camera.Position().y, m_FramebufferWidth, m_FramebufferHeight);
    }
    std::string terrainOverlay;
    if (terrainEditActive) {
        const TerrainEditConfig& tcfg = ctx.terrainEdit.Config();
        terrainOverlay = std::format("地形笔刷[{}] 半径 {:.1f} 强度 {:.1f}",
                                     TerrainBrushTypeName(tcfg.brush), tcfg.radius,
                                     tcfg.strength);
        if (tcfg.brush == BrushType::PaintLayer) {
            terrainOverlay += std::format(" | 层 {}/4", tcfg.layerIndex + 1);
        }
        if (!ctx.terrainEdit.IsAvailable() && !ctx.terrainEdit.UnavailableReason().empty()) {
            terrainOverlay += " | " + ctx.terrainEdit.UnavailableReason();
        } else {
            terrainOverlay +=
                std::format(" | 覆盖 {} cell", ctx.terrainEdit.CoverageCells().size());
        }
        if (ctx.terrainEdit.IsStroking()) {
            terrainOverlay +=
                std::format(" | 雕刻中 {} cell", ctx.terrainEdit.StrokePins().size());
        }
    }
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    // M17.3 笔刷圆环：按世界坐标沿地形高度投影到屏幕；覆盖不足时灰色显示。
    if (terrainEditActive && is3D && ctx.terrainEdit.HoverHit().hit) {
        const TerrainRayHit& hit = ctx.terrainEdit.HoverHit();
        const float radius = ctx.terrainEdit.Config().radius;
        const glm::mat4 vp = m_Camera3D.GetViewProjection();
        const auto project = [&vp, &imageMin, &avail](const glm::vec3& world,
                                                      ImVec2& outPx) -> bool {
            const glm::vec4 clip = vp * glm::vec4{world.x, world.y, world.z, 1.0f};
            if (!(clip.w > 1.0e-6f)) {
                return false;
            }
            const float ndcX = clip.x / clip.w;
            const float ndcY = clip.y / clip.w;
            const float ndcZ = clip.z / clip.w;
            if (ndcZ < -1.0f || ndcZ > 1.0f) {
                return false;
            }
            outPx = ImVec2{imageMin.x + (ndcX * 0.5f + 0.5f) * avail.x,
                           imageMin.y + (0.5f - ndcY * 0.5f) * avail.y};
            return true;
        };
        const ImU32 ringColor = ctx.terrainEdit.IsAvailable()
                                    ? IM_COL32(90, 230, 130, 230)
                                    : IM_COL32(165, 165, 172, 190);
        drawList->PushClipRect(imageMin, ImVec2{imageMin.x + avail.x, imageMin.y + avail.y}, true);
        constexpr int kSegments = 64;
        constexpr float kTwoPi = 6.28318530717958647692f;
        ImVec2 prev{0.0f, 0.0f};
        bool hasPrev = false;
        for (int i = 0; i <= kSegments; ++i) {
            const float angle = kTwoPi * static_cast<float>(i) / static_cast<float>(kSegments);
            const float wx = hit.point.x + std::cos(angle) * radius;
            const float wz = hit.point.z + std::sin(angle) * radius;
            float wy = hit.height;
            if (ctx.terrainSystem != nullptr) {
                float sampled = wy;
                if (ctx.terrainSystem->SampleHeight(wx, wz, sampled)) {
                    wy = sampled;
                }
            }
            ImVec2 px{0.0f, 0.0f};
            const bool ok = project(glm::vec3{wx, wy, wz}, px);
            if (hasPrev && ok) {
                drawList->AddLine(prev, px, ringColor, 2.5f);
            }
            prev = px;
            hasPrev = ok;
        }
        ImVec2 centerPx{0.0f, 0.0f};
        if (project(glm::vec3{hit.point.x, hit.height, hit.point.z}, centerPx)) {
            drawList->AddLine(ImVec2{centerPx.x - 7.0f, centerPx.y},
                              ImVec2{centerPx.x + 7.0f, centerPx.y}, ringColor, 2.0f);
            drawList->AddLine(ImVec2{centerPx.x, centerPx.y - 7.0f},
                              ImVec2{centerPx.x, centerPx.y + 7.0f}, ringColor, 2.0f);
        }
        drawList->PopClipRect();
    }
    const ImVec2 textSize = ImGui::CalcTextSize(overlay.c_str());
    const ImVec2 hintSize =
        overlayHint.empty() ? ImVec2{0.0f, 0.0f} : ImGui::CalcTextSize(overlayHint.c_str());
    const ImVec2 terrainSize =
        terrainOverlay.empty() ? ImVec2{0.0f, 0.0f} : ImGui::CalcTextSize(terrainOverlay.c_str());
    const ImVec2 boxMax{
        imageMin.x + std::max({textSize.x, hintSize.x, terrainSize.x}) + 12.0f,
        imageMin.y + textSize.y + hintSize.y + terrainSize.y + 12.0f};
    drawList->AddRectFilled(imageMin, boxMax, IM_COL32(0, 0, 0, 150), 3.0f);
    float overlayY = imageMin.y + 4.0f;
    drawList->AddText(ImVec2(imageMin.x + 6.0f, overlayY), IM_COL32(235, 240, 255, 220),
                      overlay.c_str());
    overlayY += textSize.y + 2.0f;
    if (!overlayHint.empty()) {
        drawList->AddText(ImVec2(imageMin.x + 6.0f, overlayY), IM_COL32(255, 205, 110, 210),
                          overlayHint.c_str());
        overlayY += hintSize.y + 2.0f;
    }
    if (!terrainOverlay.empty()) {
        const ImU32 terrainColor = ctx.terrainEdit.IsAvailable() ? IM_COL32(120, 235, 145, 225)
                                                                 : IM_COL32(255, 175, 90, 225);
        drawList->AddText(ImVec2(imageMin.x + 6.0f, overlayY), terrainColor,
                          terrainOverlay.c_str());
    }

    ImGui::End();
}

} // namespace gs::editor
