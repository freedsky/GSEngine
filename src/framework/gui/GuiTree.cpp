#include "framework/gui/GuiTree.h"

#include <algorithm>

#include "framework/Scene.h"
#include "framework/gui/UIInteractive.h"
#include "framework/gui/UILayout.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UIScrollRect.h"
#include "framework/gui/UGraphic.h"

namespace gs::gui {
namespace {

bool EntityLess(const Entity* a, const Entity* b) {
    if (a->order != b->order) {
        return a->order < b->order;
    }
    return a->id.index < b->id.index;
}

// 与 RenderTree 同序（父先子后、子按创建序），逆序收集才等价于“后画者优先”。
void CollectHitsRecursive(Entity& entity, const UiTree& tree, const glm::vec2& pointerViewport,
                          bool canvasRoot, std::vector<EntityId>& out) {
    if (!entity.active) {
        return;
    }
    if (!canvasRoot && entity.Has<UIRoot>()) {
        return; // 嵌套 UIRoot 独立成段，作为自己的根参与收集
    }

    if (const auto* children = tree.ChildrenOf(entity)) {
        for (auto it = children->rbegin(); it != children->rend(); ++it) {
            CollectHitsRecursive(**it, tree, pointerViewport, false, out);
        }
    }

    if (HitTestUIEntity(entity, pointerViewport)) {
        out.push_back(entity.id);
    }
}

} // namespace

void UiTree::Rebuild(Scene& scene) {
    children.clear();
    ownerByTransform.clear();
    roots.clear();
    scene.ForEachEntity([this](Entity& entity) {
        children[entity.transform.GetParent()].push_back(&entity);
        ownerByTransform[&entity.transform] = &entity;
        if (entity.Has<UIRoot>()) {
            roots.push_back(&entity);
        }
    });
    for (auto& [parent, list] : children) {
        (void)parent;
        std::sort(list.begin(), list.end(), EntityLess);
    }
    std::sort(roots.begin(), roots.end(), EntityLess);
}

const std::vector<Entity*>* UiTree::ChildrenOf(const Entity& entity) const noexcept {
    const auto it = children.find(&entity.transform);
    return it == children.end() ? nullptr : &it->second;
}

bool IsUIHitCandidate(const Entity& entity) {
    return entity.Has<UGraphic>() || entity.Has<UIInteractive>() || entity.Has<UIScrollRect>();
}

bool HitTestUIEntityUISpace(const Entity& entity, const glm::vec2& uiPoint) {
    if (!IsUIHitCandidate(entity)) {
        return false;
    }
    const auto* layout = entity.Get<UILayout>();
    if (layout == nullptr || !layout->layoutValid || layout->worldRect.IsEmpty()) {
        return false;
    }
    if (layout->hasClip && !layout->clipRect.Contains(uiPoint.x, uiPoint.y)) {
        return false; // 被祖先裁剪区挡住的元素不参与命中
    }
    if (const auto* scroll = entity.Get<UIScrollRect>();
        scroll != nullptr && scroll->contentOverflow &&
        !scroll->viewportRect.Contains(uiPoint.x, uiPoint.y)) {
        return false;
    }
    return layout->worldRect.Contains(uiPoint.x, uiPoint.y);
}

bool HitTestUIEntity(const Entity& entity, const glm::vec2& pointerViewport) {
    const auto* layout = entity.Get<UILayout>();
    if (layout == nullptr) {
        return false;
    }
    const float scale = layout->rootScale > 0.0001f ? layout->rootScale : 1.0f;
    return HitTestUIEntityUISpace(entity, pointerViewport / scale);
}

void CollectUIHits(const UiTree& tree, const glm::vec2& pointerViewport,
                   std::vector<EntityId>& out) {
    for (auto rootIt = tree.roots.rbegin(); rootIt != tree.roots.rend(); ++rootIt) {
        CollectHitsRecursive(**rootIt, tree, pointerViewport, true, out);
    }
}

} // namespace gs::gui
