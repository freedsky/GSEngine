#include "framework/gui/GuiRender.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "core/Log.h"
#include "assets/FontData.h"
#include "foundation/TextRenderer.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/gui/GuiRect.h"
#include "framework/gui/UIInteractive.h"
#include "framework/gui/UIImage.h"
#include "framework/gui/UILayout.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UIScrollRect.h"
#include "framework/gui/UIStackLayout.h"
#include "framework/gui/UISystem.h"
#include "framework/gui/UIText.h"
#include "framework/gui/UGraphic.h"
#include "render/Renderer2D.h"
#include "render/Renderer3D.h"
#include "render/Mesh.h"
#include "render/Sprite.h"
#include "render/Texture.h"

namespace gs::gui {
namespace {

constexpr float kLayoutEpsilon = 0.0001f;
constexpr float kClipEpsilon = 0.0001f;

UiCameraResolver g_CameraResolver{};
bool g_SsCamera2DPreview = false;
bool g_LoggedSsCameraInvalid = false;
bool g_LoggedSsCameraFallback = false;
bool g_LoggedSsPlaneDistance = false;

float SanitizeSsPlaneDistance(float value, const char* rootName) {
    if (value > 0.0f && std::isfinite(value)) {
        return value;
    }
    if (!g_LoggedSsPlaneDistance) {
        g_LoggedSsPlaneDistance = true;
        GS_LOG_WARN("UIRoot '{}': planeDistance={} 非法（须 > 0），已钳制为默认 5.0", rootName, value);
    }
    return 5.0f;
}

// ScreenSpaceCamera 解算（E3.2）：把画布钉在目标相机前方 planeDistance 处，
// 并按该平面处视锥高 / 参考分辨率高求 perUnit（透视 2d·tan(fovY/2)，正交 2·orthoSize）。
// 忽略画布自身 Transform 的位置/旋转，保留世界缩放作为 UI 内容密度缩放。
bool ResolveSsCameraLayout(UIRoot& root, Entity& rootEntity, Extent2D viewport,
                           glm::mat4& outCanvasWorld, float& outPerUnit) {
    if (g_CameraResolver.resolve == nullptr) {
        if (!g_LoggedSsCameraInvalid) {
            g_LoggedSsCameraInvalid = true;
            GS_LOG_WARN("UIRoot '{}': screenSpaceCamera 缺少宿主相机解析器，画布不绘制",
                        rootEntity.name);
        }
        return false;
    }
    UiCameraSnapshot snapshot;
    const UiCameraResolveResult result =
        g_CameraResolver.resolve(g_CameraResolver.context, root.targetCamera, snapshot);
    if (result == UiCameraResolveResult::Invalid) {
        if (!g_LoggedSsCameraInvalid) {
            g_LoggedSsCameraInvalid = true;
            GS_LOG_WARN("UIRoot '{}': screenSpaceCamera 目标相机无效/未启用，画布不绘制",
                        rootEntity.name);
        }
        return false;
    }
    if (result == UiCameraResolveResult::FallbackToActive && !g_LoggedSsCameraFallback) {
        g_LoggedSsCameraFallback = true;
        GS_LOG_WARN("UIRoot '{}': targetCamera 引用已失效（悬挂），已回落活动相机", rootEntity.name);
    }
    snapshot.camera.SetViewport(viewport);
    const float refY = root.referenceResolution.y > 0.0f ? root.referenceResolution.y : 720.0f;
    const float planeDistance = SanitizeSsPlaneDistance(root.planeDistance, rootEntity.name.c_str());
    const glm::mat4 cameraWorld = glm::inverse(snapshot.camera.GetView());
    const float frustumHeight =
        snapshot.camera.IsOrthographic()
            ? 2.0f * snapshot.camera.OrthoHalfHeight()
            : 2.0f * planeDistance *
                  std::tan(glm::radians(snapshot.camera.FovYDegrees()) * 0.5f);
    const float previewScale =
        (snapshot.previewScale > 0.0f && std::isfinite(snapshot.previewScale))
            ? snapshot.previewScale
            : 1.0f;
    float perUnit = frustumHeight / refY * previewScale;
    if (!(perUnit > 1.0e-8f) || !std::isfinite(perUnit)) {
        perUnit = 1.0f;
    }
    const glm::vec3 worldScale3D = rootEntity.transform.WorldScale3D();
    float scaleMul = (worldScale3D.x + worldScale3D.y) * 0.5f;
    if (!(scaleMul > 1.0e-5f) || !std::isfinite(scaleMul)) {
        scaleMul = 1.0f;
    }
    glm::mat4 canvasWorld = cameraWorld *
                            glm::translate(glm::mat4(1.0f),
                                           glm::vec3{0.0f, 0.0f, -planeDistance});
    canvasWorld = canvasWorld * glm::scale(glm::mat4(1.0f), glm::vec3{scaleMul});
    outCanvasWorld = canvasWorld;
    outPerUnit = perUnit;
    return true;
}

// 画布 UI 空间尺寸（WorldSpace/SS-Camera 等于参考分辨率；Overlay 等于当前视口 UI 尺寸）。
void CanvasUiSize(const UIRoot& root, float& outWidth, float& outHeight) {
    outWidth = root.canvasRect.width > 0.0f
                   ? root.canvasRect.width
                   : (root.referenceResolution.x > 0.0f ? root.referenceResolution.x : 1280.0f);
    outHeight = root.canvasRect.height > 0.0f
                    ? root.canvasRect.height
                    : (root.referenceResolution.y > 0.0f ? root.referenceResolution.y : 720.0f);
}

void UnionRect(Rect& bounds, bool& hasBounds, const Rect& rect) {
    if (rect.width <= 0.0f || rect.height <= 0.0f) {
        return;
    }
    if (!hasBounds) {
        bounds = rect;
        hasBounds = true;
        return;
    }
    const float x0 = std::min(bounds.x, rect.x);
    const float y0 = std::min(bounds.y, rect.y);
    const float x1 = std::max(bounds.Right(), rect.Right());
    const float y1 = std::max(bounds.Bottom(), rect.Bottom());
    bounds = Rect{x0, y0, x1 - x0, y1 - y0};
}

bool IsFixedAxis(const glm::vec2& anchorMin, const glm::vec2& anchorMax) noexcept {
    const glm::vec2 amin = NormalizedAnchorMin(anchorMin, anchorMax);
    const glm::vec2 amax = NormalizedAnchorMax(anchorMin, anchorMax);
    return amin.x == amax.x && amin.y == amax.y;
}

void ArrangeStack(Entity& entity, const Rect& parentRect, const UiTree& tree,
                  UIStackLayout& stack) {
    const auto it = tree.children.find(&entity.transform);
    if (it == tree.children.end()) {
        return;
    }

    std::vector<Entity*> items;
    for (Entity* child : it->second) {
        if (!child->active || child->Has<UIRoot>()) {
            continue;
        }
        const auto* childLayout = child->Get<UILayout>();
        if (childLayout == nullptr || !IsFixedAxis(childLayout->anchorMin, childLayout->anchorMax)) {
            continue;
        }
        items.push_back(child);
    }
    if (items.empty()) {
        return;
    }

    const glm::vec4 pad = stack.padding;
    const float contentLeft = parentRect.x + pad.x;
    const float contentTop = parentRect.y + pad.y;
    const float contentWidth = std::max(0.0f, parentRect.width - pad.x - pad.z);
    const float contentHeight = std::max(0.0f, parentRect.height - pad.y - pad.w);
    const bool horizontal = stack.direction == UIStackDirection::Horizontal;

    float totalMain = 0.0f;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto* childLayout = items[i]->Get<UILayout>();
        totalMain += horizontal ? childLayout->offset.z : childLayout->offset.w;
        if (i + 1 < items.size()) {
            totalMain += stack.spacing;
        }
    }

    // Main/cross axis alignment: row word (Upper/Middle/Lower) controls vertical,
    // column word (Left/Center/Right) controls horizontal; pick per stack direction.
    int hAlign = 0;
    if (stack.childAlignment == UIStackAlignment::UpperCenter ||
        stack.childAlignment == UIStackAlignment::MiddleCenter ||
        stack.childAlignment == UIStackAlignment::LowerCenter) {
        hAlign = 1;
    } else if (stack.childAlignment == UIStackAlignment::UpperRight ||
               stack.childAlignment == UIStackAlignment::MiddleRight ||
               stack.childAlignment == UIStackAlignment::LowerRight) {
        hAlign = 2;
    }
    int vAlign = 0;
    if (stack.childAlignment == UIStackAlignment::MiddleLeft ||
        stack.childAlignment == UIStackAlignment::MiddleCenter ||
        stack.childAlignment == UIStackAlignment::MiddleRight) {
        vAlign = 1;
    } else if (stack.childAlignment == UIStackAlignment::LowerLeft ||
               stack.childAlignment == UIStackAlignment::LowerCenter ||
               stack.childAlignment == UIStackAlignment::LowerRight) {
        vAlign = 2;
    }
    const int mainAlign = horizontal ? hAlign : vAlign;
    const int crossAlign = horizontal ? vAlign : hAlign;

    float mainOffset = 0.0f;
    const float mainAvail = horizontal ? contentWidth : contentHeight;
    if (mainAlign == 1) {
        mainOffset = (mainAvail - totalMain) * 0.5f;
    } else if (mainAlign == 2) {
        mainOffset = mainAvail - totalMain;
    }

    float cursor = (horizontal ? contentLeft : contentTop) + mainOffset;
    for (Entity* child : items) {
        auto* childLayout = child->Get<UILayout>();
        childLayout->layoutControlled = true;
        const float width = childLayout->offset.z;
        const float height = childLayout->offset.w;
        const float crossAvail = horizontal ? contentHeight : contentWidth;
        const float crossSize = horizontal ? height : width;
        float crossPos = horizontal ? contentTop : contentLeft;
        if (crossAlign == 1) {
            crossPos += (crossAvail - crossSize) * 0.5f;
        } else if (crossAlign == 2) {
            crossPos += crossAvail - crossSize;
        }

        float targetLeft = 0.0f;
        float targetTop = 0.0f;
        if (horizontal) {
            targetLeft = cursor;
            targetTop = crossPos;
            cursor += width + stack.spacing;
        } else {
            targetLeft = crossPos;
            targetTop = cursor;
            cursor += height + stack.spacing;
        }

        const glm::vec2 amin = NormalizedAnchorMin(childLayout->anchorMin, childLayout->anchorMax);
        childLayout->offset.x = targetLeft - (parentRect.x + amin.x * parentRect.width);
        childLayout->offset.y = targetTop - (parentRect.y + amin.y * parentRect.height);
    }
}

void ArrangeGrid(Entity& entity, const Rect& parentRect, const UiTree& tree, UIGridLayout& grid) {
    const auto it = tree.children.find(&entity.transform);
    if (it == tree.children.end()) {
        return;
    }
    std::vector<Entity*> items;
    for (Entity* child : it->second) {
        if (!child->active || child->Has<UIRoot>()) {
            continue;
        }
        const auto* childLayout = child->Get<UILayout>();
        if (childLayout == nullptr || !IsFixedAxis(childLayout->anchorMin, childLayout->anchorMax)) {
            continue;
        }
        items.push_back(child);
    }
    if (items.empty()) {
        return;
    }

    const glm::vec4 pad = grid.padding;
    const float contentLeft = parentRect.x + pad.x;
    const float contentTop = parentRect.y + pad.y;
    const float contentWidth = std::max(0.0f, parentRect.width - pad.x - pad.z);
    const float contentHeight = std::max(0.0f, parentRect.height - pad.y - pad.w);
    const glm::vec2 cell = grid.cellSize;
    const glm::vec2 sp = grid.spacing;

    const int count = static_cast<int>(items.size());
    int columns = 1;
    if (grid.constraint == UIGridConstraint::FixedColumns) {
        columns = std::max(1, grid.count);
    } else if (grid.constraint == UIGridConstraint::FixedRows) {
        const int rows = std::max(1, grid.count);
        columns = (count + rows - 1) / rows;
    } else {
        const float strideX = std::max(1.0f, cell.x + sp.x);
        columns = static_cast<int>(std::floor((contentWidth + sp.x) / strideX));
    }
    columns = std::clamp(columns, 1, count);
    const int rows = (count + columns - 1) / columns;

    int hAlign = 0;
    int vAlign = 0;
    switch (grid.childAlignment) {
    case UIStackAlignment::UpperCenter:
        hAlign = 1;
        break;
    case UIStackAlignment::UpperRight:
        hAlign = 2;
        break;
    case UIStackAlignment::MiddleLeft:
        vAlign = 1;
        break;
    case UIStackAlignment::MiddleCenter:
        hAlign = 1;
        vAlign = 1;
        break;
    case UIStackAlignment::MiddleRight:
        hAlign = 2;
        vAlign = 1;
        break;
    case UIStackAlignment::LowerLeft:
        vAlign = 2;
        break;
    case UIStackAlignment::LowerCenter:
        hAlign = 1;
        vAlign = 2;
        break;
    case UIStackAlignment::LowerRight:
        hAlign = 2;
        vAlign = 2;
        break;
    case UIStackAlignment::UpperLeft:
    default:
        break;
    }

    const float gridW = columns * cell.x + (columns - 1) * sp.x;
    const float gridH = rows * cell.y + (rows - 1) * sp.y;
    const float blockLeft = contentLeft + (hAlign == 1 ? (contentWidth - gridW) * 0.5f
                                     : (hAlign == 2 ? contentWidth - gridW : 0.0f));
    const float blockTop = contentTop + (vAlign == 1 ? (contentHeight - gridH) * 0.5f
                                    : (vAlign == 2 ? contentHeight - gridH : 0.0f));

    for (int i = 0; i < count; ++i) {
        Entity* child = items[static_cast<std::size_t>(i)];
        auto* childLayout = child->Get<UILayout>();
        childLayout->layoutControlled = true;
        const int col = i % columns;
        const int row = i / columns;
        const float cw = childLayout->offset.z;
        const float ch = childLayout->offset.w;
        const float cellLeft = blockLeft + col * (cell.x + sp.x);
        const float cellTop = blockTop + row * (cell.y + sp.y);
        const float targetLeft =
            cellLeft + (hAlign == 1 ? (cell.x - cw) * 0.5f : (hAlign == 2 ? cell.x - cw : 0.0f));
        const float targetTop =
            cellTop + (vAlign == 1 ? (cell.y - ch) * 0.5f : (vAlign == 2 ? cell.y - ch : 0.0f));
        const glm::vec2 amin =
            NormalizedAnchorMin(childLayout->anchorMin, childLayout->anchorMax);
        childLayout->offset.x = targetLeft - (parentRect.x + amin.x * parentRect.width);
        childLayout->offset.y = targetTop - (parentRect.y + amin.y * parentRect.height);
    }
}

void GatherDescendantBounds(const Entity& parent, const UiTree& tree, bool& hasBounds,
                            Rect& bounds) {
    const auto it = tree.children.find(&parent.transform);
    if (it == tree.children.end()) {
        return;
    }
    for (Entity* child : it->second) {
        if (!child->active || child->Has<UIRoot>()) {
            continue;
        }
        if (const auto* layout = child->Get<UILayout>();
            layout != nullptr && layout->layoutValid) {
            UnionRect(bounds, hasBounds, layout->worldRect);
        }
        // 内层滚动区只把自身视口矩形计入外层内容，不把其被裁剪的内容重复计入。
        if (child->Has<UIScrollRect>()) {
            continue;
        }
        GatherDescendantBounds(*child, tree, hasBounds, bounds);
    }
}

void TranslateLayoutSubtree(Entity& parent, const glm::vec2& delta, const UiTree& tree) {
    const auto it = tree.children.find(&parent.transform);
    if (it == tree.children.end()) {
        return;
    }
    for (Entity* child : it->second) {
        if (!child->active || child->Has<UIRoot>()) {
            continue;
        }
        if (auto* layout = child->Get<UILayout>(); layout != nullptr && layout->layoutValid) {
            layout->worldRect.x += delta.x;
            layout->worldRect.y += delta.y;
        }
        if (auto* childScroll = child->Get<UIScrollRect>(); childScroll != nullptr) {
            childScroll->viewportRect.x += delta.x;
            childScroll->viewportRect.y += delta.y;
            childScroll->contentRect.x += delta.x;
            childScroll->contentRect.y += delta.y;
        }
        TranslateLayoutSubtree(*child, delta, tree);
    }
}

void LayoutScroll(Entity& entity, UIScrollRect& scroll, const Rect& parentRect,
                  const UiTree& tree) {
    Rect viewport = parentRect;
    if (const auto* layout = entity.Get<UILayout>(); layout != nullptr && layout->layoutValid) {
        viewport = layout->worldRect;
    }
    scroll.viewportRect = viewport;

    bool hasBounds = false;
    Rect content{};
    GatherDescendantBounds(entity, tree, hasBounds, content);
    scroll.contentRect = content;

    const bool overflow =
        hasBounds && viewport.width > 0.0f && viewport.height > 0.0f &&
        (content.x < viewport.x - kLayoutEpsilon ||
         content.Right() > viewport.Right() + kLayoutEpsilon ||
         content.y < viewport.y - kLayoutEpsilon ||
         content.Bottom() > viewport.Bottom() + kLayoutEpsilon);
    scroll.contentOverflow = overflow;

    glm::vec2 minOffset{0.0f, 0.0f};
    glm::vec2 maxOffset{0.0f, 0.0f};
    if (hasBounds) {
        // Keep offset 0 inside the range: top/left padding should not be eaten by initial clamp.
        if (scroll.horizontal && content.width > viewport.width + kLayoutEpsilon) {
            minOffset.x = std::min(0.0f, viewport.Right() - content.Right());
            maxOffset.x = std::max(0.0f, viewport.x - content.x);
        }
        if (scroll.vertical && content.height > viewport.height + kLayoutEpsilon) {
            minOffset.y = std::min(0.0f, viewport.Bottom() - content.Bottom());
            maxOffset.y = std::max(0.0f, viewport.y - content.y);
        }
    }
    scroll.minOffset = minOffset;
    scroll.maxOffset = maxOffset;

    glm::vec2 offset = scroll.scrollOffset;
    offset.x = scroll.horizontal ? std::clamp(offset.x, minOffset.x, maxOffset.x) : 0.0f;
    offset.y = scroll.vertical ? std::clamp(offset.y, minOffset.y, maxOffset.y) : 0.0f;
    scroll.scrollOffset = offset;
    if (std::abs(offset.x) > kLayoutEpsilon || std::abs(offset.y) > kLayoutEpsilon) {
        TranslateLayoutSubtree(entity, offset, tree);
    }
}

// 沿 Transform 子链向下解析布局；非 UI 分组实体（无 UILayout）把父矩形原样透传。
// 嵌套的 UIRoot 作为独立画布处理：不在这里继续向下走，它自己会作为根被处理。
glm::vec2 PreferredContentSize(Entity& entity, const UiTree& tree, TextRenderer* textRenderer) {
    if (const auto* text = entity.Get<UIText>()) {
        if (textRenderer != nullptr && text->font != nullptr && text->fontTexture != nullptr &&
            !text->text.empty()) {
            textRenderer->SetFont(text->font, text->fontTexture);
            TextStyle style;
            const int px = text->font->PixelSize();
            style.scale = (px > 0 && text->size > 0.0f) ? text->size / static_cast<float>(px) : 1.0f;
            if (!(style.scale > 0.0f)) {
                style.scale = 1.0f;
            }
            style.align = text->align;
            if (const auto* layout = entity.Get<UILayout>();
                layout != nullptr && layout->offset.z > 0.0f) {
                style.wrapWidth = layout->offset.z;
            }
            const TextMetrics m = textRenderer->Measure(text->text, style);
            return glm::vec2{m.size.x, m.size.y};
        }
        return glm::vec2{-1.0f, -1.0f};
    }
    const auto it = tree.children.find(&entity.transform);
    if (it == tree.children.end()) {
        return glm::vec2{-1.0f, -1.0f};
    }
    std::vector<Entity*> items;
    for (Entity* c : it->second) {
        if (!c->active || c->Has<UIRoot>()) {
            continue;
        }
        if (c->Get<UILayout>() != nullptr) {
            items.push_back(c);
        }
    }
    if (items.empty()) {
        return glm::vec2{-1.0f, -1.0f};
    }
    if (const auto* grid = entity.Get<UIGridLayout>()) {
        const int n = static_cast<int>(items.size());
        int cols = 1;
        if (grid->constraint == UIGridConstraint::FixedColumns) {
            cols = std::max(1, grid->count);
        } else if (grid->constraint == UIGridConstraint::FixedRows) {
            const int rows = std::max(1, grid->count);
            cols = (n + rows - 1) / rows;
        } else {
            cols = n;
        }
        cols = std::clamp(cols, 1, n);
        const int rows = (n + cols - 1) / cols;
        const float w =
            cols * grid->cellSize.x + (cols - 1) * grid->spacing.x + grid->padding.x + grid->padding.z;
        const float h =
            rows * grid->cellSize.y + (rows - 1) * grid->spacing.y + grid->padding.y + grid->padding.w;
        return glm::vec2{w, h};
    }
    if (const auto* stack = entity.Get<UIStackLayout>()) {
        const bool horiz = stack->direction == UIStackDirection::Horizontal;
        float main = 0.0f;
        float cross = 0.0f;
        int cnt = 0;
        for (Entity* c : items) {
            const auto* cl = c->Get<UILayout>();
            const float cw = cl->offset.z;
            const float ch = cl->offset.w;
            main += horiz ? cw : ch;
            cross = std::max(cross, horiz ? ch : cw);
            ++cnt;
        }
        if (cnt > 1) {
            main += stack->spacing * static_cast<float>(cnt - 1);
        }
        const float w = (horiz ? main : cross) + stack->padding.x + stack->padding.z;
        const float h = (horiz ? cross : main) + stack->padding.y + stack->padding.w;
        return glm::vec2{w, h};
    }
    return glm::vec2{-1.0f, -1.0f};
}

void ApplyContentFit(Entity& entity, UILayout& layout, const UiTree& tree, TextRenderer* textRenderer) {
    const auto* fitter = entity.Get<UIContentSizeFitter>();
    if (fitter == nullptr) {
        return;
    }
    const glm::vec2 pref = PreferredContentSize(entity, tree, textRenderer);
    const glm::vec2 amin = NormalizedAnchorMin(layout.anchorMin, layout.anchorMax);
    const glm::vec2 amax = NormalizedAnchorMax(layout.anchorMin, layout.anchorMax);
    if (amin.x == amax.x && fitter->horizontalFit != UIContentFitMode::Unconstrained &&
        pref.x >= 0.0f) {
        layout.offset.z = std::max(0.0f, pref.x);
    }
    if (amin.y == amax.y && fitter->verticalFit != UIContentFitMode::Unconstrained &&
        pref.y >= 0.0f) {
        layout.offset.w = std::max(0.0f, pref.y);
    }
}

void LayoutRecursive(Entity& entity, const Rect& parentRect, float rootScale, const UiTree& tree,
                     bool canvasRoot, TextRenderer* textRenderer) {
    if (!entity.active) {
        return; // 禁用子树不参与布局（运行时字段保持无效）
    }
    if (!canvasRoot && entity.Has<UIRoot>()) {
        return;
    }

    Rect childParent = parentRect;
    if (auto* layout = entity.Get<UILayout>()) {
        ApplyContentFit(entity, *layout, tree, textRenderer);
        layout->worldRect =
            ResolveRect(layout->anchorMin, layout->anchorMax, layout->offset, parentRect);
        layout->rootScale = rootScale;
        layout->layoutValid = true;
        childParent = layout->worldRect;
    }

    if (auto* grid = entity.Get<UIGridLayout>(); grid != nullptr) {
        ArrangeGrid(entity, childParent, tree, *grid);
    } else if (auto* stack = entity.Get<UIStackLayout>(); stack != nullptr) {
        ArrangeStack(entity, childParent, tree, *stack);
    }

    const auto it = tree.children.find(&entity.transform);
    if (it != tree.children.end()) {
        for (Entity* child : it->second) {
            LayoutRecursive(*child, childParent, rootScale, tree, false, textRenderer);
        }
    }

    if (auto* scroll = entity.Get<UIScrollRect>(); scroll != nullptr) {
        LayoutScroll(entity, *scroll, childParent, tree);
    }
}

void ApplyLayout(Scene& scene, const UiTree& tree, TextRenderer* textRenderer) {
    scene.ForEachEntity([](Entity& entity) {
        if (auto* layout = entity.Get<UILayout>()) {
            layout->layoutValid = false;
            layout->layoutControlled = false;
            layout->hasClip = false;
            layout->clipRect = Rect{};
        }
        if (auto* scroll = entity.Get<UIScrollRect>()) {
            scroll->viewportRect = Rect{};
            scroll->contentRect = Rect{};
            scroll->minOffset = glm::vec2{0.0f, 0.0f};
            scroll->maxOffset = glm::vec2{0.0f, 0.0f};
            scroll->contentOverflow = false;
        }
    });

    const Extent2D viewport = UISystem::Viewport();
    for (Entity* rootEntity : tree.roots) {
        auto* root = rootEntity->Get<UIRoot>();
        if (root == nullptr) {
            continue;
        }
        root->canvasWorldValid = false;
        root->canvasWorld = glm::mat4{1.0f};
        root->canvasPerUnit = 1.0f;
        if (root->renderMode == UIRootRenderMode::WorldSpace) {
            // 世界空间画布：尺寸取参考分辨率（UI 单位），世界变换由所在实体 Transform 解算。
            const float refX = root->referenceResolution.x > 0.0f ? root->referenceResolution.x : 1280.0f;
            const float refY = root->referenceResolution.y > 0.0f ? root->referenceResolution.y : 720.0f;
            const Rect canvasRect{0.0f, 0.0f, refX, refY};
            root->runtimeScale = 1.0f;
            root->canvasRect = canvasRect;
            const glm::vec2 worldScaleXY = rootEntity->transform.WorldScale();
            float perUnit = root->worldScale * (worldScaleXY.x + worldScaleXY.y) * 0.5f;
            if (!(perUnit > 0.00001f)) {
                perUnit = 1.0f;
            }
            root->worldOrigin = rootEntity->transform.WorldPosition();
            root->worldPivot = glm::vec2{refX * 0.5f, refY * 0.5f};
            root->worldPerUnit = perUnit;
            root->worldRotation = rootEntity->transform.WorldRotation();
            root->worldPlaneValid = true;
            root->canvasWorld = rootEntity->transform.WorldMatrix();
            root->canvasPerUnit = root->worldScale > 0.00001f ? root->worldScale : 0.01f;
            root->canvasWorldValid = true;
            LayoutRecursive(*rootEntity, canvasRect, 1.0f, tree, true, textRenderer);
        } else if (root->renderMode == UIRootRenderMode::ScreenSpaceCamera) {
            // Screen Space - Camera（E3）：画布跟随目标相机，尺寸取参考分辨率（UI 单位）。
            root->worldPlaneValid = false;
            const float refX =
                root->referenceResolution.x > 0.0f ? root->referenceResolution.x : 1280.0f;
            const float refY =
                root->referenceResolution.y > 0.0f ? root->referenceResolution.y : 720.0f;
            const Rect canvasRect{0.0f, 0.0f, refX, refY};
            root->runtimeScale = 1.0f;
            root->canvasRect = canvasRect;
            glm::mat4 canvasWorld{1.0f};
            float perUnit = 1.0f;
            if (ResolveSsCameraLayout(*root, *rootEntity, viewport, canvasWorld, perUnit)) {
                root->canvasWorld = canvasWorld;
                root->canvasPerUnit = perUnit;
                root->canvasWorldValid = true;
            }
            LayoutRecursive(*rootEntity, canvasRect, 1.0f, tree, true, textRenderer);
        } else {
            // Overlay：屏幕空间画布（与 Unity Screen Space - Overlay 一致，忽略 Transform/相机；
            // 编辑器 Scene 视图与运行时都按视口铺屏）。
            root->worldPlaneValid = false;
            const float scale = root->ResolveScale(viewport);
            const Rect canvasRect = root->ResolveCanvasRect(viewport);
            root->runtimeScale = scale;
            root->canvasRect = canvasRect;
            LayoutRecursive(*rootEntity, canvasRect, scale, tree, true, textRenderer);
        }
    }
}

void AssignClipRecursive(Entity& entity, const UiTree& tree, bool hasInherited,
                         const Rect& inherited, bool canvasRoot) {
    if (!entity.active) {
        return;
    }
    if (!canvasRoot && entity.Has<UIRoot>()) {
        return;
    }
    if (auto* layout = entity.Get<UILayout>()) {
        layout->hasClip = hasInherited;
        layout->clipRect = hasInherited ? inherited : Rect{};
    }

    bool childHasClip = hasInherited;
    Rect childClip = inherited;
    if (const auto* scroll = entity.Get<UIScrollRect>(); scroll != nullptr && scroll->contentOverflow) {
        childClip = hasInherited ? IntersectRects(inherited, scroll->viewportRect)
                                 : scroll->viewportRect;
        childHasClip = true;
    }
    if (entity.Has<UIRectMask>()) {
        if (const auto* maskLayout = entity.Get<UILayout>();
            maskLayout != nullptr && !maskLayout->worldRect.IsEmpty()) {
            childClip = hasInherited ? IntersectRects(inherited, maskLayout->worldRect)
                                     : maskLayout->worldRect;
            childHasClip = true;
        }
    }

    const auto it = tree.children.find(&entity.transform);
    if (it == tree.children.end()) {
        return;
    }
    for (Entity* child : it->second) {
        AssignClipRecursive(*child, tree, childHasClip, childClip, false);
    }
}

void ApplyClips(const UiTree& tree) {
    for (Entity* rootEntity : tree.roots) {
        AssignClipRecursive(*rootEntity, tree, false, Rect{}, true);
    }
}

bool IntersectCanvasPlane(const UIRoot& root, const glm::vec3& rayOrigin, const glm::vec3& rayDir,
                          glm::vec2& outUiPoint) {
    if (!root.canvasWorldValid || !(root.canvasPerUnit > 1.0e-8f)) {
        return false;
    }
    const glm::vec3 planePoint = glm::vec3(root.canvasWorld * glm::vec4{0.0f, 0.0f, 0.0f, 1.0f});
    glm::vec3 normal = glm::vec3(root.canvasWorld * glm::vec4{0.0f, 0.0f, 1.0f, 0.0f});
    const float nLen = glm::length(normal);
    if (!(nLen > 1.0e-8f)) {
        return false;
    }
    normal /= nLen;
    const float denom = glm::dot(rayDir, normal);
    if (std::abs(denom) < 1.0e-6f) {
        return false; // 射线与画布平行
    }
    const float tHit = glm::dot(planePoint - rayOrigin, normal) / denom;
    if (tHit < 0.0f) {
        return false; // 交点在射线后方
    }
    const glm::vec3 hitWorld = rayOrigin + rayDir * tHit;
    const glm::vec4 localM = glm::inverse(root.canvasWorld) * glm::vec4{hitWorld, 1.0f};
    if (std::abs(localM.w) < 1.0e-8f) {
        return false;
    }
    const float invW = 1.0f / localM.w;
    float canvasW = 0.0f;
    float canvasH = 0.0f;
    CanvasUiSize(root, canvasW, canvasH);
    outUiPoint = glm::vec2{(localM.x * invW) / root.canvasPerUnit + canvasW * 0.5f,
                           -(localM.y * invW) / root.canvasPerUnit + canvasH * 0.5f};
    return true;
}

void CollectUnifiedRecursive(Entity& entity, const UiTree& tree, const glm::vec2& uiPoint,
                             EntityId canvasRootId, bool canvasRoot, std::vector<UiHit>& out) {
    if (!entity.active) {
        return;
    }
    if (!canvasRoot && entity.Has<UIRoot>()) {
        return; // 嵌套 UIRoot 独立成段
    }
    if (const auto* children = tree.ChildrenOf(entity)) {
        for (auto it = children->rbegin(); it != children->rend(); ++it) {
            CollectUnifiedRecursive(**it, tree, uiPoint, canvasRootId, false, out);
        }
    }
    if (HitTestUIEntityUISpace(entity, uiPoint)) {
        out.push_back(UiHit{entity.id, canvasRootId, uiPoint});
    }
}

// World Space 拾取：在世界画布子树内按绘制逆序找最上层命中（uiPoint 为画布 UI 空间坐标）。
EntityId PickWorldRootRecursive(Entity& entity, const UiTree& tree, const glm::vec2& uiPoint,
                                bool canvasRoot) {
    if (!entity.active) {
        return EntityId{};
    }
    if (!canvasRoot && entity.Has<UIRoot>()) {
        return EntityId{}; // 嵌套 UIRoot 独立成段
    }
    if (const auto* children = tree.ChildrenOf(entity)) {
        for (auto it = children->rbegin(); it != children->rend(); ++it) {
            if (EntityId hit = PickWorldRootRecursive(**it, tree, uiPoint, false);
                !hit.IsNull()) {
                return hit;
            }
        }
    }
    return HitTestUIEntityUISpace(entity, uiPoint) ? entity.id : EntityId{};
}

// 世界空间画布变换装饰器：把 UI 单位的精灵/四边形按画布平面（平移 + 等比缩放 + 绕视轴旋转）
// 映射到世界坐标后转发。与 GuiClipRenderer 组合使用：内层做世界变换、外层按 UI 单位裁剪。
class GuiCanvasTransformRenderer final : public IRenderer2D {
public:
    GuiCanvasTransformRenderer(IRenderer2D& inner, const glm::vec2& origin, const glm::vec2& pivot,
                               float perUnit, float rotation)
        : m_Inner(inner),
          m_Origin(origin),
          m_Pivot(pivot),
          m_Per(perUnit > 0.00001f ? perUnit : 1.0f),
          m_Rotation(rotation) {}

    void BeginScene(const Camera2D& camera) override { m_Inner.BeginScene(camera); }

    void DrawSprite(const Sprite& sprite) override {
        Sprite out = sprite;
        const glm::vec2 rel = (sprite.position - m_Pivot) * m_Per;
        const float c = std::cos(m_Rotation);
        const float s = std::sin(m_Rotation);
        out.position = m_Origin + glm::vec2{rel.x * c - rel.y * s, rel.x * s + rel.y * c};
        out.size = sprite.size * m_Per;
        out.rotation = sprite.rotation + m_Rotation;
        m_Inner.DrawSprite(out);
    }

    void DrawQuad(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color,
                  u8 layer = 0, u16 order = 0) override {
        const glm::vec2 rel = (center - m_Pivot) * m_Per;
        const float c = std::cos(m_Rotation);
        const float s = std::sin(m_Rotation);
        const glm::vec2 pos = m_Origin + glm::vec2{rel.x * c - rel.y * s, rel.x * s + rel.y * c};
        m_Inner.DrawQuad(pos, size * m_Per, color, layer, order);
    }

    u16 AllocateOrderRange(u16 count) override { return m_Inner.AllocateOrderRange(count); }
    void EndScene() override { m_Inner.EndScene(); }
    [[nodiscard]] const Renderer2DStats& Stats() const noexcept override { return m_Inner.Stats(); }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Inner.IsValid(); }

private:
    IRenderer2D& m_Inner;
    glm::vec2 m_Origin;
    glm::vec2 m_Pivot;
    float m_Per;
    float m_Rotation;
};

} // namespace

// 单层裁剪代理：只对与当前裁剪矩形部分相交的 UI 四边形做 CPU 裁剪并重算 UV，
// 完全在视口内时原样转发（保持原有合批）；文本字形经同一代理 DrawSprite 自动生效。
class GuiClipRenderer final : public IRenderer2D {
public:
    explicit GuiClipRenderer(IRenderer2D& inner) : m_Inner(inner) {}

    void PushClip(const Rect& clipRect) {
        Rect next = clipRect;
        if (!m_Clips.empty()) {
            next = IntersectRects(m_Clips.back(), clipRect);
        }
        m_Clips.push_back(next);
    }

    void PopClip() {
        if (!m_Clips.empty()) {
            m_Clips.pop_back();
        }
    }

    void BeginScene(const Camera2D& camera) override { m_Inner.BeginScene(camera); }

    void DrawSprite(const Sprite& sprite) override {
        if (m_Clips.empty()) {
            m_Inner.DrawSprite(sprite);
            return;
        }
        const Rect& clip = m_Clips.back();
        if (clip.width <= 0.0f || clip.height <= 0.0f) {
            return;
        }
        if (sprite.rotation != 0.0f || sprite.size.x <= 0.0f || sprite.size.y <= 0.0f) {
            // UI 布局不产生旋转；旋转精灵不做轴向裁剪，避免错误裁切。
            m_Inner.DrawSprite(sprite);
            return;
        }
        const Rect dest{sprite.position.x - sprite.size.x * 0.5f,
                        sprite.position.y - sprite.size.y * 0.5f, sprite.size.x, sprite.size.y};
        const Rect visible = IntersectRects(dest, clip);
        if (visible.width <= 0.0f || visible.height <= 0.0f) {
            return;
        }
        const bool fullCover = visible.x <= dest.x + kClipEpsilon &&
                               visible.y <= dest.y + kClipEpsilon &&
                               visible.Right() >= dest.Right() - kClipEpsilon &&
                               visible.Bottom() >= dest.Bottom() - kClipEpsilon;
        if (fullCover) {
            m_Inner.DrawSprite(sprite);
            return;
        }
        const float fracL = (visible.x - dest.x) / dest.width;
        const float fracT = (visible.y - dest.y) / dest.height;
        const float fracR = (visible.Right() - dest.x) / dest.width;
        const float fracB = (visible.Bottom() - dest.y) / dest.height;

        Sprite clipped = sprite;
        clipped.position = glm::vec2{visible.x + visible.width * 0.5f,
                                     visible.y + visible.height * 0.5f};
        clipped.size = glm::vec2{visible.width, visible.height};
        clipped.uv = Rect{sprite.uv.x + sprite.uv.width * fracL,
                          sprite.uv.y + sprite.uv.height * fracT,
                          sprite.uv.width * (fracR - fracL),
                          sprite.uv.height * (fracB - fracT)};
        m_Inner.DrawSprite(clipped);
    }

    void DrawQuad(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color,
                  u8 layer = 0, u16 order = 0) override {
        if (m_Clips.empty()) {
            m_Inner.DrawQuad(center, size, color, layer, order);
            return;
        }
        const Rect& clip = m_Clips.back();
        if (clip.width <= 0.0f || clip.height <= 0.0f || size.x <= 0.0f || size.y <= 0.0f) {
            return;
        }
        const Rect dest{center.x - size.x * 0.5f, center.y - size.y * 0.5f, size.x, size.y};
        const Rect visible = IntersectRects(dest, clip);
        if (visible.width <= 0.0f || visible.height <= 0.0f) {
            return;
        }
        const bool fullCover = visible.x <= dest.x + kClipEpsilon &&
                               visible.y <= dest.y + kClipEpsilon &&
                               visible.Right() >= dest.Right() - kClipEpsilon &&
                               visible.Bottom() >= dest.Bottom() - kClipEpsilon;
        if (fullCover) {
            m_Inner.DrawQuad(center, size, color, layer, order);
            return;
        }
        const glm::vec2 visibleCenter{visible.x + visible.width * 0.5f,
                                      visible.y + visible.height * 0.5f};
        m_Inner.DrawQuad(visibleCenter, glm::vec2{visible.width, visible.height}, color, layer,
                         order);
    }

    u16 AllocateOrderRange(u16 count) override { return m_Inner.AllocateOrderRange(count); }

    void EndScene() override { m_Inner.EndScene(); }

    [[nodiscard]] const Renderer2DStats& Stats() const noexcept override {
        return m_Inner.Stats();
    }

    [[nodiscard]] bool IsValid() const noexcept override { return m_Inner.IsValid(); }

private:
    IRenderer2D& m_Inner;
    std::vector<Rect> m_Clips;
};

namespace {

void RenderTree(Entity& entity, const UiTree& tree, GuiRenderContext& ctx, bool canvasRoot) {
    if (!entity.active) {
        return; // 禁用实体隐藏整棵子树（与 Unity 行为一致）
    }
    if (!canvasRoot && entity.Has<UIRoot>()) {
        return; // 嵌套 UIRoot 独立成段渲染
    }

    if (const auto* layout = entity.Get<UILayout>();
        layout != nullptr && layout->layoutValid && !layout->worldRect.IsEmpty()) {
        const bool pushedClip = layout->hasClip;
        if (pushedClip) {
            ctx.PushClipRect(layout->clipRect);
        }
        const auto* interactive = entity.Get<UIInteractive>();
        ctx.entity = entity.id;
        ctx.hasGraphic = entity.Has<UGraphic>();
        ctx.tint = interactive != nullptr ? interactive->StateTint(entity.id)
                                          : glm::vec4{1.0f, 1.0f, 1.0f, 1.0f};
        // P2-E1：SpriteSwap 过渡——按状态切换本实体 UIImage 的运行时贴图。
        if (interactive != nullptr && interactive->transition == UITransitionMode::SpriteSwap) {
            if (auto* image = entity.Get<UIImage>()) {
                const ITexture* picked = interactive->SpriteForState(interactive->State(entity.id));
                if (picked != nullptr) {
                    image->texture = picked;
                }
            }
        }
        if (entity.Has<UIShadow>()) {
            entity.Get<UIShadow>()->DrawBehind(ctx, entity, layout->worldRect);
        }
        if (entity.Has<UIOutline>()) {
            entity.Get<UIOutline>()->DrawBehind(ctx, entity, layout->worldRect);
        }
        const bool maskedOut =
            entity.Has<UIRectMask>() && !entity.Get<UIRectMask>()->showMaskGraphic;
        if (const auto* graphic = entity.Get<UGraphic>(); graphic != nullptr && !maskedOut) {
            graphic->Draw(ctx, layout->worldRect);
        }
        if (interactive != nullptr) {
            interactive->DrawVisual(ctx, layout->worldRect, entity.id, ctx.hasGraphic);
        }
        if (pushedClip) {
            ctx.PopClipRect();
        }
    }

    const auto it = tree.children.find(&entity.transform);
    if (it == tree.children.end()) {
        return;
    }
    for (Entity* child : it->second) {
        RenderTree(*child, tree, ctx, false);
    }
}

} // namespace

u16 GuiRenderContext::AllocateOrders(u16 count) {
    return renderer != nullptr ? renderer->AllocateOrderRange(count) : 0;
}

void GuiRenderContext::SubmitQuad(const Rect& destRect, const Rect& uvRect, const ITexture* texture,
                                  const glm::vec4& color, u16 order) {
    if (renderer == nullptr || destRect.IsEmpty()) {
        return;
    }
    const glm::vec2 center{destRect.x + destRect.width * 0.5f,
                           destRect.y + destRect.height * 0.5f};
    const glm::vec2 size{destRect.width, destRect.height};
    if (texture == nullptr) {
        renderer->DrawQuad(center, size, color, layer, order);
        return;
    }
    Sprite sprite;
    sprite.texture = texture;
    sprite.position = center;
    sprite.size = size;
    sprite.uv = uvRect;
    sprite.tint = color;
    sprite.layer = layer;
    sprite.order = order;
    renderer->DrawSprite(sprite);
}

bool GuiRenderContext::EnsureFont(const FontData* font, const ITexture* texture) {
    if (textRenderer == nullptr || font == nullptr || texture == nullptr) {
        return false;
    }
    if (boundFont == font && boundFontTexture == texture) {
        return true;
    }
    if (!textRenderer->SetFont(font, texture)) {
        return false;
    }
    boundFont = font;
    boundFontTexture = texture;
    return true;
}

void GuiRenderContext::PushClipRect(const Rect& clipRect) {
    if (clipper != nullptr) {
        clipper->PushClip(clipRect);
    }
}

void GuiRenderContext::PopClipRect() {
    if (clipper != nullptr) {
        clipper->PopClip();
    }
}

Camera2D MakeCanvasCamera(const Extent2D& viewport, float scale) {
    Camera2D camera;
    camera.SetViewport(viewport);
    const float s = (scale > 0.0001f) ? scale : 1.0f;
    camera.SetZoom(s);
    // Camera2D 的 position 是视口中心：让可视范围恰好是 [0, W/s] x [0, H/s]。
    camera.SetPosition({static_cast<float>(viewport.width) * 0.5f / s,
                        static_cast<float>(viewport.height) * 0.5f / s});
    return camera;
}

void SetUiCameraResolver(const UiCameraResolver& resolver) {
    g_CameraResolver = resolver;
}

void ClearUiCameraResolver() {
    g_CameraResolver = UiCameraResolver{};
}

UiCameraResolver CurrentUiCameraResolver() {
    return g_CameraResolver;
}

void SetUiSsCamera2DPreview(bool enabled) {
    g_SsCamera2DPreview = enabled;
}

bool HasUiSsCamera2DPreview() noexcept {
    return g_SsCamera2DPreview;
}

// 2D 视图 SS-Camera 屏幕空间预览：画布 UI 坐标 ↔ 视口像素（按视口高度适配、居中，与相机视锥一致）。
bool SsCamera2DScreenUiPoint(const UIRoot& root, const glm::vec2& viewportPx, glm::vec2& outUi) {
    if (!g_SsCamera2DPreview) {
        return false;
    }
    const Extent2D vp = UISystem::Viewport();
    if (vp.IsEmpty() || root.canvasRect.IsEmpty() || !(root.canvasRect.height > 0.0f)) {
        return false;
    }
    const float scale = static_cast<float>(vp.height) / root.canvasRect.height;
    if (!(scale > 1.0e-6f)) {
        return false;
    }
    const glm::vec2 center{static_cast<float>(vp.width) * 0.5f,
                           static_cast<float>(vp.height) * 0.5f};
    outUi = (viewportPx - center) / scale +
            glm::vec2{root.canvasRect.width * 0.5f, root.canvasRect.height * 0.5f};
    return true;
}

void UpdateLayout(Scene& scene, TextRenderer* textRenderer) {
    UiTree tree;
    UpdateLayout(scene, tree, textRenderer);
}

void UpdateLayout(Scene& scene, UiTree& tree, TextRenderer* textRenderer) {
    tree.Rebuild(scene);
    ApplyLayout(scene, tree, textRenderer);
    ApplyClips(tree);
}

bool ResolveCanvasPointerUI(Entity& canvasRoot, const glm::vec2& pointerViewportPx,
                            const UiWorldPointerSource& source, glm::vec2& outUiPoint) {
    if (!canvasRoot.active) {
        return false;
    }
    const auto* root = canvasRoot.Get<UIRoot>();
    if (root == nullptr) {
        return false;
    }
    if (root->renderMode == UIRootRenderMode::Overlay) {
        const float scale = root->runtimeScale > 0.0001f ? root->runtimeScale : 1.0f;
        outUiPoint = pointerViewportPx / scale;
        return true;
    }
    if (root->renderMode == UIRootRenderMode::ScreenSpaceCamera && g_SsCamera2DPreview) {
        return SsCamera2DScreenUiPoint(*root, pointerViewportPx, outUiPoint);
    }
    if (source.camera3d != nullptr) {
        if (!root->canvasWorldValid) {
            return false;
        }
        const Extent2D viewport = UISystem::Viewport();
        if (viewport.IsEmpty()) {
            return false;
        }
        glm::vec3 origin{};
        glm::vec3 dir{};
        if (!source.camera3d->ScreenPointToRay(pointerViewportPx, viewport, origin, dir)) {
            return false;
        }
        return IntersectCanvasPlane(*root, origin, dir, outUiPoint);
    }
    if (source.camera2d != nullptr && root->renderMode == UIRootRenderMode::WorldSpace &&
        root->worldPlaneValid) {
        const glm::vec2 worldPoint = source.camera2d->ScreenToWorld(pointerViewportPx);
        const float c = std::cos(-root->worldRotation);
        const float s = std::sin(-root->worldRotation);
        const glm::vec2 d = (worldPoint - root->worldOrigin) / root->worldPerUnit;
        outUiPoint = glm::vec2{d.x * c - d.y * s, d.x * s + d.y * c} + root->worldPivot;
        return true;
    }
    return false;
}

void CollectUIHitsUnified(const UiTree& tree, const glm::vec2& pointerViewportPx,
                          const UiWorldPointerSource& source, std::vector<UiHit>& outHits) {
    outHits.clear();
    // Overlay 命中链整体位于世界画布之上。
    for (auto rootIt = tree.roots.rbegin(); rootIt != tree.roots.rend(); ++rootIt) {
        Entity* rootEntity = *rootIt;
        const auto* root = rootEntity != nullptr ? rootEntity->Get<UIRoot>() : nullptr;
        if (root == nullptr || !rootEntity->active ||
            root->renderMode != UIRootRenderMode::Overlay) {
            continue;
        }
        const float scale = root->runtimeScale > 0.0001f ? root->runtimeScale : 1.0f;
        const glm::vec2 uiPoint = pointerViewportPx / scale;
        CollectUnifiedRecursive(*rootEntity, tree, uiPoint, rootEntity->id, true, outHits);
    }
    // 世界空间 / ScreenSpaceCamera 画布：按相机反投影到解算平面再命中。
    for (auto rootIt = tree.roots.rbegin(); rootIt != tree.roots.rend(); ++rootIt) {
        Entity* rootEntity = *rootIt;
        const auto* root = rootEntity != nullptr ? rootEntity->Get<UIRoot>() : nullptr;
        if (root == nullptr || !rootEntity->active ||
            root->renderMode == UIRootRenderMode::Overlay) {
            continue;
        }
        glm::vec2 uiPoint{0.0f, 0.0f};
        if (!ResolveCanvasPointerUI(*rootEntity, pointerViewportPx, source, uiPoint)) {
            continue;
        }
        CollectUnifiedRecursive(*rootEntity, tree, uiPoint, rootEntity->id, true, outHits);
    }
}

void RenderUI(Scene& scene, IRenderer2D& renderer, TextRenderer* textRenderer, u8 layer,
              const Camera2D* worldCamera) {
    const Extent2D viewport = UISystem::Viewport();
    if (viewport.IsEmpty() || !renderer.IsValid()) {
        return;
    }

    UiTree tree;
    UpdateLayout(scene, tree, textRenderer);

    for (Entity* rootEntity : tree.roots) {
        const auto* root = rootEntity->Get<UIRoot>();
        if (root == nullptr || !rootEntity->active) {
            continue;
        }
        const ITexture* fallback = root->defaultTexture;
        if (fallback != nullptr &&
            (!fallback->IsValid() || fallback->Width() <= 0 || fallback->Height() <= 0)) {
            fallback = nullptr;
        }

        if (root->renderMode == UIRootRenderMode::ScreenSpaceCamera) {
            if (!g_SsCamera2DPreview) {
                // ScreenSpaceCamera：由 RenderUIWorld3D 的 3D 段负责。
                continue;
            }
            // 2D 视图：屏幕空间预览（按参考分辨率布局、视口高度适配居中，与相机视锥等比）。
            const float refX =
                root->canvasRect.width > 0.0f ? root->canvasRect.width : 1280.0f;
            const float refY =
                root->canvasRect.height > 0.0f ? root->canvasRect.height : 720.0f;
            const float scale = static_cast<float>(viewport.height) / refY;
            Camera2D camera;
            camera.SetViewport(viewport);
            camera.SetZoom(scale);
            camera.SetPosition({refX * 0.5f, refY * 0.5f});
            GuiClipRenderer clipRenderer(renderer);
            clipRenderer.BeginScene(camera);
            GuiRenderContext ctx;
            ctx.renderer = &clipRenderer;
            ctx.textRenderer = textRenderer;
            ctx.clipper = &clipRenderer;
            ctx.layer = layer;
            ctx.rootDefaultTexture = fallback;
            RenderTree(*rootEntity, tree, ctx, true);
            clipRenderer.EndScene();
            continue;
        }
        if (root->renderMode == UIRootRenderMode::WorldSpace) {
            // 世界空间：无世界相机时跳过（3D 视图由 RenderUIWorld3D 负责，2D 视图由 E5 路径负责）。
            if (worldCamera == nullptr || !root->worldPlaneValid) {
                continue;
            }
            GuiCanvasTransformRenderer xform(renderer, root->worldOrigin, root->worldPivot,
                                             root->worldPerUnit, root->worldRotation);
            GuiClipRenderer clipRenderer(xform);
            clipRenderer.BeginScene(*worldCamera);
            GuiRenderContext ctx;
            ctx.renderer = &clipRenderer;
            ctx.textRenderer = textRenderer;
            ctx.clipper = &clipRenderer;
            ctx.layer = layer;
            ctx.rootDefaultTexture = fallback;
            RenderTree(*rootEntity, tree, ctx, true);
            clipRenderer.EndScene();
            continue;
        }

        // Overlay：独立屏幕空间相机段（现状不变）。
        const float scale = root->runtimeScale > 0.0f ? root->runtimeScale : 1.0f;
        const Camera2D camera = MakeCanvasCamera(viewport, scale);
        GuiClipRenderer clipRenderer(renderer);
        clipRenderer.BeginScene(camera);
        GuiRenderContext ctx;
        ctx.renderer = &clipRenderer;
        ctx.textRenderer = textRenderer;
        ctx.clipper = &clipRenderer;
        ctx.layer = layer;
        ctx.rootDefaultTexture = fallback;
        RenderTree(*rootEntity, tree, ctx, true);
        clipRenderer.EndScene();
    }
}

// 收集器：把 TextRenderer 通过 IRenderer2D 提交的字形 Sprite 记录下来（不真正绘制），
// 供 3D 文本逐字形转成 3D 四边形。仅 E6.2 内部使用。
class GuiSpriteCollector final : public IRenderer2D {
public:
    std::vector<Sprite> sprites;

    void BeginScene(const Camera2D& camera) override { (void)camera; }
    void DrawSprite(const Sprite& sprite) override { sprites.push_back(sprite); }
    void DrawQuad(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color,
                  u8 layer = 0, u16 order = 0) override {
        Sprite s;
        s.position = center;
        s.size = size;
        s.tint = color;
        s.layer = layer;
        s.order = order;
        sprites.push_back(s);
    }
    u16 AllocateOrderRange(u16 count) override { (void)count; return 0; }
    void EndScene() override {}
    [[nodiscard]] const Renderer2DStats& Stats() const noexcept override {
        static Renderer2DStats stats;
        return stats;
    }
    [[nodiscard]] bool IsValid() const noexcept override { return true; }
};

void RenderUIWorld3D(Scene& scene, IRenderer3D& renderer, const Mesh& unitQuad,
                     TextRenderer* textRenderer) {
    if (!renderer.IsValid() || !unitQuad.IsValid()) {
        return;
    }
    UiTree tree;
    UpdateLayout(scene, tree, textRenderer);

    for (Entity* rootEntity : tree.roots) {
        const auto* root = rootEntity->Get<UIRoot>();
        if (root == nullptr || !rootEntity->active ||
            root->renderMode == UIRootRenderMode::Overlay ||
            (root->renderMode == UIRootRenderMode::ScreenSpaceCamera && g_SsCamera2DPreview) ||
            !root->canvasWorldValid) {
            continue;
        }
        float refX = 0.0f;
        float refY = 0.0f;
        CanvasUiSize(*root, refX, refY);
        const float perUnit = root->canvasPerUnit > 0.000001f ? root->canvasPerUnit : 0.01f;
        const glm::mat4& canvasWorld = root->canvasWorld;
        const ITexture* fallback = root->defaultTexture;
        if (fallback != nullptr &&
            (!fallback->IsValid() || fallback->Width() <= 0 || fallback->Height() <= 0)) {
            fallback = nullptr;
        }

        GuiSpriteCollector collector;
        GuiClipRenderer clipRenderer(collector);
        GuiRenderContext ctx;
        ctx.renderer = &clipRenderer;
        ctx.textRenderer = textRenderer;
        ctx.clipper = &clipRenderer;
        ctx.layer = kDefaultUILayer;
        ctx.rootDefaultTexture = fallback;
        RenderTree(*rootEntity, tree, ctx, true);

        for (const Sprite& sprite : collector.sprites) {
            if (sprite.size.x <= 0.0f || sprite.size.y <= 0.0f) {
                continue;
            }
            const glm::vec2 centerUi = sprite.position;
            // UI(左上原点, y 向下) → 画布平面局部(3D y 向上)：x 居中、y 取反。
            const glm::vec3 local{(centerUi.x - refX * 0.5f) * perUnit,
                                  -(centerUi.y - refY * 0.5f) * perUnit, 0.0f};
            glm::mat4 model = canvasWorld * glm::translate(glm::mat4(1.0f), local);
            if (sprite.rotation != 0.0f) {
                model = model * glm::rotate(glm::mat4(1.0f), -sprite.rotation,
                                            glm::vec3{0.0f, 0.0f, 1.0f});
            }
            model = model * glm::scale(glm::mat4(1.0f),
                                       glm::vec3{sprite.size.x * perUnit, sprite.size.y * perUnit,
                                                 1.0f});
            if (sprite.texture != nullptr) {
                renderer.DrawMeshUV(unitQuad, model, sprite.texture, sprite.tint, sprite.uv);
            } else {
                renderer.DrawMesh(unitQuad, model, nullptr, sprite.tint);
            }
        }
    }
}

EntityId PickUIEntity(Scene& scene, const glm::vec2& viewportPx) {
    UiTree tree;
    UpdateLayout(scene, tree);

    const UiWorldPointerSource emptySource{};
    std::vector<UiHit> hits;
    CollectUIHitsUnified(tree, viewportPx, emptySource, hits);
    return hits.empty() ? EntityId{} : hits.front().entity;
}

EntityId PickUIEntityWorld(Scene& scene, const glm::vec2& worldPoint) {
    UiTree tree;
    UpdateLayout(scene, tree);

    for (auto rootIt = tree.roots.rbegin(); rootIt != tree.roots.rend(); ++rootIt) {
        Entity* rootEntity = *rootIt;
        const auto* root = rootEntity->Get<UIRoot>();
        if (root == nullptr || !rootEntity->active ||
            root->renderMode != UIRootRenderMode::WorldSpace || !root->worldPlaneValid) {
            continue;
        }
        // 世界点 → 画布 UI 空间（逆变换，与 GuiCanvasTransformRenderer 正变换互逆）。
        const float c = std::cos(-root->worldRotation);
        const float s = std::sin(-root->worldRotation);
        const glm::vec2 d = (worldPoint - root->worldOrigin) / root->worldPerUnit;
        const glm::vec2 uiPoint = glm::vec2{d.x * c - d.y * s, d.x * s + d.y * c} + root->worldPivot;
        if (EntityId hit = PickWorldRootRecursive(*rootEntity, tree, uiPoint, true); !hit.IsNull()) {
            return hit;
        }
    }
    return EntityId{};
}

EntityId PickUIEntityWorld3D(Scene& scene, const glm::vec3& rayOrigin, const glm::vec3& rayDir) {
    UiTree tree;
    UpdateLayout(scene, tree);

    for (auto rootIt = tree.roots.rbegin(); rootIt != tree.roots.rend(); ++rootIt) {
        Entity* rootEntity = *rootIt;
        const auto* root = rootEntity->Get<UIRoot>();
        if (root == nullptr || !rootEntity->active ||
            root->renderMode == UIRootRenderMode::Overlay || !root->canvasWorldValid) {
            continue;
        }
        glm::vec2 uiPoint{0.0f, 0.0f};
        if (!IntersectCanvasPlane(*root, rayOrigin, rayDir, uiPoint)) {
            continue;
        }
        if (EntityId hit = PickWorldRootRecursive(*rootEntity, tree, uiPoint, true); !hit.IsNull()) {
            return hit;
        }
    }
    return EntityId{};
}

} // namespace gs::gui
