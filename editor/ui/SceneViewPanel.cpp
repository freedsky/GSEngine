#include "editor/ui/SceneViewPanel.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <vector>

#include "imgui.h"

#include "app/EngineContext.h"
#include "core/Log.h"
#include "editor/core/EditorContext.h"
#include "editor/ui/EditorLayout.h"
#include "editor/ui/ImGuiBackend.h"
#include "foundation/Renderer2DFactory.h"
#include "framework/Scene.h"
#include "render/Device.h"
#include "render/Framebuffer.h"
#include "render/Renderer2D.h"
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

// 与 Scene::MakeSprite 同规则取基准尺寸：显式 size 优先 → 纹理原始尺寸 → 1×1。
glm::vec2 SpriteBaseSize(const gs::SpriteRenderer& sprite) {
    if (sprite.size.x > 0.0f && sprite.size.y > 0.0f) {
        return sprite.size;
    }
    if (sprite.texture != nullptr) {
        return glm::vec2{static_cast<float>(sprite.texture->Width()),
                         static_cast<float>(sprite.texture->Height())};
    }
    return glm::vec2{1.0f, 1.0f};
}

// 世界空间 OBB：与 Scene::MakeSprite 完全同口径——
//   中心 = WorldPosition，旋转 = WorldRotation，尺寸 = 基准尺寸 × WorldScale。
// 选中框与拾取都按它算，才能和画面上旋转后的精灵对齐。
struct WorldObb {
    glm::vec2 center{0.0f, 0.0f};
    glm::vec2 half{0.0f, 0.0f}; // 局部半宽半高（已乘世界缩放），旋转前
    float rotation = 0.0f;      // 弧度，与 SpriteBatch 的旋转矩阵同号
};

WorldObb ComputeSpriteWorldObb(gs::Entity& entity, const gs::SpriteRenderer& sprite) {
    WorldObb obb;
    obb.center = entity.transform.WorldPosition();
    obb.half = glm::abs(SpriteBaseSize(sprite) * entity.transform.WorldScale()) * 0.5f;
    obb.rotation = entity.transform.WorldRotation();
    return obb;
}

glm::vec2 RotateVec(const glm::vec2& v, float radians) {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return glm::vec2{v.x * c - v.y * s, v.x * s + v.y * c};
}

bool ObbContains(const WorldObb& obb, const glm::vec2& worldPos) {
    const glm::vec2 delta = worldPos - obb.center;
    const float c = std::cos(obb.rotation);
    const float s = std::sin(obb.rotation);
    // 把点转回 OBB 局部坐标（R(-θ)）再按半宽半高判断。
    const float lx = delta.x * c + delta.y * s;
    const float ly = -delta.x * s + delta.y * c;
    return std::abs(lx) <= obb.half.x && std::abs(ly) <= obb.half.y;
}

// 拾取规则：worldPos 落在哪些带 SpriteRenderer 的实体旋转包围盒内 → 取 layer 最大的；
// layer 相同取创建序（Entity::order）更大的（近似"后画者优先"，与层级树顺序口径一致）。
gs::Entity* PickEntity(gs::Scene& scene, const glm::vec2& worldPos) {
    gs::Entity* best = nullptr;
    int bestLayer = -1;
    u64 bestOrder = 0;
    scene.ForEachEntity([&](gs::Entity& entity) {
        const auto* sprite = entity.Get<gs::SpriteRenderer>();
        if (sprite == nullptr) {
            return;
        }
        const WorldObb box = ComputeSpriteWorldObb(entity, *sprite);
        if (!ObbContains(box, worldPos)) {
            return;
        }
        const int layer = std::clamp(sprite->layer, 0, 255);
        if (best == nullptr || layer > bestLayer || (layer == bestLayer && entity.order >= bestOrder)) {
            best = &entity;
            bestLayer = layer;
            bestOrder = entity.order;
        }
    });
    return best;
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
    m_NeedResetView = true;
}

void SceneViewPanel::Shutdown() {
    // 先放 FBO（纹理/帧缓冲）再放渲染器；都必须在 GL 上下文仍存活时执行。
    m_UiText.SetFont(nullptr, nullptr);
    gs::gui::UISystem::Reset();
    m_Framebuffer.reset();
    m_Renderer.reset();
    m_FramebufferWidth = 0;
    m_FramebufferHeight = 0;
    m_PendingWidth = 0;
    m_PendingHeight = 0;
    m_SettleWidth = 0;
    m_SettleHeight = 0;
    m_Panning = false;
}

void SceneViewPanel::ResetView() {
    m_FollowOrigin = true;
    m_NeedResetView = true;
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

bool SceneViewPanel::EnsureFramebuffer(EditorContext& ctx, int width, int height) {
    (void)ctx;
    if (m_Framebuffer == nullptr) {
        gs::FramebufferDesc desc;
        desc.width = width;
        desc.height = height;
        desc.filter = gs::TextureFilter::Linear; // 编辑器缩放后画面平滑（不做像素完美）
        desc.depth = false;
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
    // 面板被隐藏（视图菜单取消勾选 / 右上角关闭）：跳过离屏渲染，别为空面板白付一帧。
    // 重新显示时 Draw 会把最新可用区写进 m_PendingWidth/Height，尺寸/场景代次照常对齐。
    if (!ctx.showSceneView) {
        return;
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

    gs::IDevice& device = ctx.engine.device;

    m_Framebuffer->Bind(); // Bind 内部已把视口设成 FBO 尺寸
    device.SetViewport(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
    device.SetClearColor(kSceneViewClearColor);
    device.Clear();

    // 编辑态只刷新世界矩阵，绝不调 Scene::Update（否则 Animator 等组件会自己动起来）。
    ctx.scene->RefreshTransforms();

    // 网格单独成一段先画完：网格与无纹理实体的排序键完全相同（layer 0 / order 0 /
    // 同一张 1×1 白纹理），单批内排序会落到 y 键上——视野下半部的网格线中心更靠下，
    // 于是会被排到实体后面，看起来像"新建实体在网格/背景之后"。分成两段提交后，
    // 网格永远先于场景精灵落屏，与排序键无关。
    m_Renderer->BeginScene(m_Camera);
    DrawGrid();
    m_Renderer->EndScene();

    m_Renderer->BeginScene(m_Camera);
    ctx.scene->Render(*m_Renderer);
    DrawSelectionOverlay(ctx);
    m_Renderer->EndScene();

    // 通用 UI（M1）：每个 UIRoot 使用独立屏幕空间相机段，不依赖 m_Camera 的平移/缩放。
    gs::gui::UISystem::BeginFrame(gs::Extent2D{m_FramebufferWidth, m_FramebufferHeight});
    gs::gui::RenderUI(*ctx.scene, *m_Renderer, &m_UiText, gs::gui::kDefaultUILayer);
    DrawUIEditOverlays(ctx);

    m_Framebuffer->Unbind();
    // 把视口还给窗口默认帧缓冲（ImGui 随后要用）；清屏色由 EditorLayer 重新设置。
    device.SetViewport(ctx.engine.windowSize);
}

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
    if (ImGui::SmallButton("重置视角")) {
        ResetView();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("中键/Alt+左键平移 · 滚轮缩放 · F 聚焦");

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
    // GL 离屏纹理原点在左下，而引擎 2D 世界（Camera2D）原点在左上、y 向下：
    // 贴进 ImGui 时必须翻 V（uv0=(0,1)、uv1=(1,0)），否则画面上下颠倒。
    ImGui::Image(ImGuiBackend::ToTexture(m_Framebuffer->ColorAttachment()), avail,
                 ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));
    const bool hovered = ImGui::IsItemHovered();
    // 记录本帧图像矩形，供下一帧 OnEvent 把鼠标换算到 UI 视口像素并路由给 UISystem。
    m_ImageScreenMin = glm::vec2{imageMin.x, imageMin.y};
    m_ImageScreenSize = glm::vec2{avail.x, avail.y};
    m_ImageRectValid = true;
    m_LastImageHovered = hovered;

    // ---- 相机交互（仅鼠标悬停在图像上时生效）----
    ImGuiIO& io = ImGui::GetIO();

    // 显示尺寸（avail）与当前 FBO 尺寸可能差一帧（面板刚改大小时 FBO 尚未重建），
    // 坐标换算按比例缩放，保证缩放锚点与拾取位置准确。
    const float scaleX = static_cast<float>(m_FramebufferWidth) / avail.x;
    const float scaleY = static_cast<float>(m_FramebufferHeight) / avail.y;
    const auto toFramebuffer = [&](const ImVec2& screenPos) -> glm::vec2 {
        return glm::vec2{(screenPos.x - imageMin.x) * scaleX, (screenPos.y - imageMin.y) * scaleY};
    };

    // 平移：中键或 Alt+左键按住拖动（开始于图像内后，拖出面板也继续跟手）
    const bool panButtonDown = ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
                               (io.KeyAlt && ImGui::IsMouseDown(ImGuiMouseButton_Left));
    if (hovered && panButtonDown) {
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

    const bool uiOwnsWheel =
        ctx.play.IsPlaying() && gs::gui::UISystem::IsPointerOverUI();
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

    // 全局快捷键 F（动作表 → requestFocusSelection）：相机聚焦到选中实体。
    if (ctx.requestFocusSelection) {
        ctx.requestFocusSelection = false;
        if (gs::Entity* selected = ctx.scene->Find(ctx.selection.Primary())) {
            m_Camera.SetPosition(selected->transform.WorldPosition());
            m_FollowOrigin = false;
        }
    }

    // 发布当前缩放到上下文：状态栏显示「缩放 200%」用（M4.3）。
    ctx.sceneViewZoom = m_Camera.Zoom();

    // ---- 拾取与拖动（M3.6 世界实体 / M3 UI 布局，仅编辑态）----
    // 编辑态先做精确 UI 拾取：命中 UI 实体后只选中/拖动 UILayout.offset，不再穿透到世界。
    // UI 拖动中：offset 按光标位移换算为 UI 单位实时写入；松开时一条 ComponentFieldCommand。
    // 世界拖动中：local = inverse(parentWorld) * (起点世界坐标 + 光标世界位移)；
    // 松开：位置真的变了才入栈一条 TransformCommand（整次拖拽 = 一条撤销）。
    const bool editable = ctx.IsEditable();
    if (m_DraggingUILayout) {
        gs::Entity* dragged = ctx.scene->Find(m_DragUIEntity);
        if (dragged == nullptr || !editable || dragged->Get<gs::gui::UILayout>() == nullptr) {
            m_DraggingUILayout = false;
            m_DragUIEntity = EntityId{};
            m_DragUILayoutBefore = nlohmann::json::object();
        } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            auto* layout = dragged->Get<gs::gui::UILayout>();
            const glm::vec2 mouseFb = toFramebuffer(io.MousePos);
            const float scale = m_DragUILayoutScale > 0.0001f ? m_DragUILayoutScale : 1.0f;
            const glm::vec2 deltaUi = (mouseFb - m_DragUIStartPointerFb) / scale;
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
            glm::vec2 local = targetWorld;
            if (gs::Transform* parent = dragged->transform.GetParent(); parent != nullptr) {
                const glm::mat4 inverseParent = glm::inverse(parent->WorldMatrix());
                const glm::vec4 localPoint =
                    inverseParent * glm::vec4{targetWorld.x, targetWorld.y, 0.0f, 1.0f};
                local = glm::vec2{localPoint.x, localPoint.y};
            }
            dragged->transform.SetLocalPosition(local);
        } else {
            const TransformValues after = TransformValues::Capture(dragged->transform);
            if (after != m_DragBefore) {
                ctx.undo.Push(std::make_unique<TransformCommand>(*ctx.scene, m_DragEntity,
                                                                 m_DragBefore, after, "拖动实体"));
            }
            m_DraggingEntity = false;
            m_DragEntity = EntityId{};
        }
    } else if (editable && hovered && !io.KeyAlt &&
               ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const glm::vec2 mouseFb = toFramebuffer(io.MousePos);
        const EntityId uiPicked = gs::gui::PickUIEntity(*ctx.scene, mouseFb);
        if (!uiPicked.IsNull()) {
            ctx.selection.Select(uiPicked);
            gs::Entity* pickedUI = ctx.scene->Find(uiPicked);
            if (pickedUI != nullptr) {
                auto* layout = pickedUI->Get<gs::gui::UILayout>();
                if (layout != nullptr && !layout->layoutControlled) {
                    m_DraggingUILayout = true;
                    m_DragUIEntity = uiPicked;
                    m_DragUIStartPointerFb = mouseFb;
                    m_DragUILayoutScale =
                        layout->rootScale > 0.0001f ? layout->rootScale : 1.0f;
                    m_DragUILayoutStartOffset = layout->offset;
                    m_DragUILayoutBefore = nlohmann::json::object();
                    layout->ToJson(m_DragUILayoutBefore);
                    GS_LOG_INFO("编辑器: 开始拖动 UI 布局 '{}'", pickedUI->name);
                }
            }
        } else {
            const glm::vec2 world = m_Camera.ScreenToWorld(mouseFb);
            gs::Entity* picked = PickEntity(*ctx.scene, world);
            if (picked != nullptr) {
                ctx.selection.Select(picked->id);
                m_DraggingEntity = true;
                m_DragEntity = picked->id;
                m_DragStartWorld = world;
                m_DragStartWorldPos = picked->transform.WorldPosition();
                m_DragBefore = TransformValues::Capture(picked->transform);
            } else {
                ctx.selection.Clear();
            }
        }
    }

    // 左上角叠加相机状态：缩放 / 相机中心 / 离屏尺寸（验收时用来核对缩放锚点）。
    const std::string overlay =
        std::format("缩放 {:.0f}%  相机 ({:.1f}, {:.1f})  离屏 {}x{}", m_Camera.Zoom() * 100.0f,
                    m_Camera.Position().x, m_Camera.Position().y, m_FramebufferWidth,
                    m_FramebufferHeight);
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImVec2 textSize = ImGui::CalcTextSize(overlay.c_str());
    const ImVec2 boxMax{imageMin.x + textSize.x + 12.0f, imageMin.y + textSize.y + 8.0f};
    drawList->AddRectFilled(imageMin, boxMax, IM_COL32(0, 0, 0, 150), 3.0f);
    drawList->AddText(ImVec2(imageMin.x + 6.0f, imageMin.y + 4.0f), IM_COL32(235, 240, 255, 220),
                      overlay.c_str());

    ImGui::End();
}

} // namespace gs::editor
