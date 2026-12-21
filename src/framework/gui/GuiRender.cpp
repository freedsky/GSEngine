#include "framework/gui/GuiRender.h"

#include <algorithm>
#include <cmath>
#include <vector>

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
#include "render/Sprite.h"
#include "render/Texture.h"

namespace gs::gui {
namespace {

constexpr float kLayoutEpsilon = 0.0001f;
constexpr float kClipEpsilon = 0.0001f;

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
void LayoutRecursive(Entity& entity, const Rect& parentRect, float rootScale, const UiTree& tree,
                     bool canvasRoot) {
    if (!entity.active) {
        return; // 禁用子树不参与布局（运行时字段保持无效）
    }
    if (!canvasRoot && entity.Has<UIRoot>()) {
        return;
    }

    Rect childParent = parentRect;
    if (auto* layout = entity.Get<UILayout>()) {
        layout->worldRect =
            ResolveRect(layout->anchorMin, layout->anchorMax, layout->offset, parentRect);
        layout->rootScale = rootScale;
        layout->layoutValid = true;
        childParent = layout->worldRect;
    }

    if (auto* stack = entity.Get<UIStackLayout>(); stack != nullptr) {
        ArrangeStack(entity, childParent, tree, *stack);
    }

    const auto it = tree.children.find(&entity.transform);
    if (it != tree.children.end()) {
        for (Entity* child : it->second) {
            LayoutRecursive(*child, childParent, rootScale, tree, false);
        }
    }

    if (auto* scroll = entity.Get<UIScrollRect>(); scroll != nullptr) {
        LayoutScroll(entity, *scroll, childParent, tree);
    }
}

void ApplyLayout(Scene& scene, const UiTree& tree) {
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
        const float scale = root->ResolveScale(viewport);
        const Rect canvasRect = root->ResolveCanvasRect(viewport);
        root->runtimeScale = scale;
        root->canvasRect = canvasRect;
        LayoutRecursive(*rootEntity, canvasRect, scale, tree, true);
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
        if (const auto* graphic = entity.Get<UGraphic>()) {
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

void UpdateLayout(Scene& scene) {
    UiTree tree;
    UpdateLayout(scene, tree);
}

void UpdateLayout(Scene& scene, UiTree& tree) {
    tree.Rebuild(scene);
    ApplyLayout(scene, tree);
    ApplyClips(tree);
}

void RenderUI(Scene& scene, IRenderer2D& renderer, TextRenderer* textRenderer, u8 layer) {
    const Extent2D viewport = UISystem::Viewport();
    if (viewport.IsEmpty() || !renderer.IsValid()) {
        return;
    }

    UiTree tree;
    UpdateLayout(scene, tree);

    // 每个 UIRoot 独立成一段（M8.4 起 renderMode 形式化，本期恒 Overlay：屏幕空间叠加，
    // 永远画在世界段之后；Camera Space / World Space 属扩展位，届时在这里按模式分支）。
    for (Entity* rootEntity : tree.roots) {
        const auto* root = rootEntity->Get<UIRoot>();
        if (root == nullptr || !rootEntity->active) {
            continue;
        }
        const float scale = root->runtimeScale > 0.0f ? root->runtimeScale : 1.0f;
        const Camera2D camera = MakeCanvasCamera(viewport, scale);
        const ITexture* fallback = root->defaultTexture;
        if (fallback != nullptr &&
            (!fallback->IsValid() || fallback->Width() <= 0 || fallback->Height() <= 0)) {
            fallback = nullptr;
        }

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

EntityId PickUIEntity(Scene& scene, const glm::vec2& viewportPx) {
    UiTree tree;
    UpdateLayout(scene, tree);

    std::vector<EntityId> hits;
    CollectUIHits(tree, viewportPx, hits);
    return hits.empty() ? EntityId{} : hits.front();
}

} // namespace gs::gui
