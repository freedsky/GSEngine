#include "framework/gui/UISystem.h"

#include <utility>
#include <vector>

#include "core/Event.h"
#include "core/Log.h"
#include "framework/Scene.h"
#include "framework/gui/GuiRender.h"
#include "framework/gui/GuiTree.h"
#include "framework/gui/UIInteractive.h"
#include "framework/gui/UILayout.h"
#include "framework/gui/UIScrollRect.h"
#include "framework/gui/UIRoot.h"

namespace gs::gui {
namespace {

Extent2D g_Viewport{0, 0};

bool g_HasPointer = false;
glm::vec2 g_PointerPx{0.0f, 0.0f};
bool g_PointerDown = false;
EntityId g_Hovered{};
EntityId g_Pressed{};
EntityId g_Focused{};
bool g_PointerOverUI = false;
std::vector<EntityId> g_HitChain;
UiWorldPointerSource g_PointerSource{};

EntityId FindScrollTarget(Scene& scene, const std::vector<EntityId>& hitChain) {
    for (const EntityId& id : hitChain) {
        Entity* entity = scene.Find(id);
        if (entity == nullptr || !entity->active) {
            continue;
        }
        const auto* scroll = entity->Get<UIScrollRect>();
        if (scroll != nullptr && scroll->CanScroll()) {
            return id;
        }
    }
    return EntityId{};
}

void LogScrollOffset(const Entity& entity, const UIScrollRect& scroll) {
    GS_LOG_INFO("UI 交互: 滚动区 '{}' 偏移=({:.1f}, {:.1f}) 范围=({:.1f}, {:.1f})~({:.1f}, {:.1f})",
                entity.name, scroll.scrollOffset.x, scroll.scrollOffset.y, scroll.minOffset.x,
                scroll.minOffset.y, scroll.maxOffset.x, scroll.maxOffset.y);
}

EntityId ResolveInteractiveTarget(Scene& scene, const std::vector<EntityId>& hitChain,
                                  const UiTree& tree) {
    if (hitChain.empty()) {
        return EntityId{};
    }
    Entity* top = scene.Find(hitChain.front());
    while (top != nullptr) {
        if (top->Get<UIInteractive>() != nullptr) {
            return top->id;
        }
        const Transform* parentTransform = top->transform.GetParent();
        if (parentTransform == nullptr) {
            break;
        }
        const auto parentIt = tree.ownerByTransform.find(parentTransform);
        if (parentIt == tree.ownerByTransform.end()) {
            break;
        }
        top = parentIt->second;
    }
    return EntityId{};
}

void ClearIfStale(Scene& scene, EntityId& id) {
    if (id.IsNull()) {
        return;
    }
    Entity* entity = scene.Find(id);
    if (entity == nullptr || !entity->active) {
        id = EntityId{};
    }
}

Entity* FindCanvasRoot(Entity& owner, const UiTree& tree) {
    Entity* current = &owner;
    while (current != nullptr) {
        if (current->Has<UIRoot>()) {
            return current;
        }
        const Transform* parent = current->transform.GetParent();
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

bool ResolveEntityPointerUI(const UiTree& tree, Entity& owner, const glm::vec2& pointerPx,
                            glm::vec2& outUiPoint) {
    Entity* root = FindCanvasRoot(owner, tree);
    if (root == nullptr) {
        return false;
    }
    return ResolveCanvasPointerUI(*root, pointerPx, g_PointerSource, outUiPoint);
}

// 用最新指针位置刷新布局、命中链、hover/overUI，并清理已失效的按下/焦点句柄。
void UpdatePointerAndHits(Scene& scene, const glm::vec2& pointerPx, UiTree& tree) {
    g_PointerPx = pointerPx;
    g_HasPointer = true;

    UpdateLayout(scene, tree);

    std::vector<UiHit> hits;
    CollectUIHitsUnified(tree, pointerPx, g_PointerSource, hits);
    g_HitChain.clear();
    g_HitChain.reserve(hits.size());
    for (const UiHit& hit : hits) {
        g_HitChain.push_back(hit.entity);
    }
    g_PointerOverUI = !g_HitChain.empty();
    g_Hovered = ResolveInteractiveTarget(scene, g_HitChain, tree);

    ClearIfStale(scene, g_Pressed);
    ClearIfStale(scene, g_Focused);
    if (g_Pressed.IsNull()) {
        g_PointerDown = false;
    }
}

UIInteractionContext MakeContext(Scene& scene, Entity& owner, const UiTree& tree,
                                 const glm::vec2& pointerViewport) {
    UIInteractionContext ctx{scene, owner};
    if (const auto* layout = owner.Get<UILayout>(); layout != nullptr) {
        ctx.rect = layout->worldRect;
        ctx.rootScale = layout->rootScale > 0.0001f ? layout->rootScale : 1.0f;
    }
    ctx.pointer = pointerViewport / ctx.rootScale;
    glm::vec2 uiPoint{0.0f, 0.0f};
    if (ResolveEntityPointerUI(tree, owner, pointerViewport, uiPoint)) {
        ctx.pointer = uiPoint;
    }
    return ctx;
}

bool IsMouseEvent(EventType type) noexcept {
    return type == EventType::MouseMoved || type == EventType::MouseButtonPressed ||
           type == EventType::MouseButtonReleased || type == EventType::MouseScrolled;
}

} // namespace

void UISystem::BeginFrame(const Extent2D& viewport) {
    g_Viewport = viewport;
}

void UISystem::SetWorldPointerSource(const UiWorldPointerSource& source) {
    g_PointerSource = source;
}

void UISystem::Reset() {
    g_Viewport = Extent2D{0, 0};
    g_HasPointer = false;
    g_PointerPx = glm::vec2{0.0f, 0.0f};
    g_PointerDown = false;
    g_Hovered = EntityId{};
    g_Pressed = EntityId{};
    g_Focused = EntityId{};
    g_PointerOverUI = false;
    g_HitChain.clear();
    g_PointerSource = UiWorldPointerSource{};
    ClearUiCameraResolver();
    SetUiSsCamera2DPreview(false);
}

const Extent2D& UISystem::Viewport() noexcept {
    return g_Viewport;
}

bool UISystem::HandleEvent(Scene& scene, Event& event, const glm::vec2* pointerViewportPx) {
    const EventType type = event.GetType();
    if (!IsMouseEvent(type) || g_Viewport.IsEmpty()) {
        return false;
    }

    glm::vec2 pointerPx = g_HasPointer ? g_PointerPx : glm::vec2{0.0f, 0.0f};
    if (pointerViewportPx != nullptr) {
        pointerPx = *pointerViewportPx;
    } else if (type == EventType::MouseMoved) {
        const auto& moveEvent = static_cast<const MouseMovedEvent&>(event);
        pointerPx = glm::vec2{moveEvent.X(), moveEvent.Y()};
    }
    const bool hadPointer = g_HasPointer;
    const glm::vec2 previousPointerPx = g_PointerPx;

    UiTree tree;
    UpdatePointerAndHits(scene, pointerPx, tree);

    switch (type) {
    case EventType::MouseMoved: {
        const bool consumed = g_PointerOverUI || !g_Pressed.IsNull();
        if (!g_Pressed.IsNull()) {
            if (Entity* pressedEntity = scene.Find(g_Pressed); pressedEntity != nullptr) {
                if (auto* interactive = pressedEntity->Get<UIInteractive>(); interactive != nullptr) {
                    const UIInteractionContext ctx =
                        MakeContext(scene, *pressedEntity, tree, pointerPx);
                    interactive->OnPointerDrag(ctx);
                } else if (auto* scroll = pressedEntity->Get<UIScrollRect>(); scroll != nullptr) {
                    if (hadPointer) {
                        const glm::vec2 deltaPx = pointerPx - previousPointerPx;
                        const auto* layout = pressedEntity->Get<UILayout>();
                        const float scale =
                            (layout != nullptr && layout->rootScale > 0.0001f) ? layout->rootScale
                                                                                : 1.0f;
                        glm::vec2 deltaUi = deltaPx / scale;
                        glm::vec2 curUi{0.0f, 0.0f};
                        glm::vec2 prevUi{0.0f, 0.0f};
                        if (ResolveEntityPointerUI(tree, *pressedEntity, pointerPx, curUi) &&
                            ResolveEntityPointerUI(tree, *pressedEntity, previousPointerPx,
                                                   prevUi)) {
                            deltaUi = curUi - prevUi;
                        }
                        scroll->ScrollBy(deltaUi);
                    }
                }
            }
        }
        return consumed;
    }
    case EventType::MouseButtonPressed: {
        const auto& buttonEvent = static_cast<const MouseButtonPressedEvent&>(event);
        if (buttonEvent.GetButton() != MouseButton::Left) {
            return g_PointerOverUI;
        }
        if (!g_Pressed.IsNull()) {
            return g_PointerOverUI;
        }
        const EntityId targetId = g_Hovered;
        if (!targetId.IsNull()) {
            if (Entity* target = scene.Find(targetId); target != nullptr) {
                if (auto* interactive = target->Get<UIInteractive>();
                    interactive != nullptr && interactive->interactable) {
                    const bool consumed = g_PointerOverUI;
                    g_Pressed = targetId;
                    g_Focused = targetId;
                    g_PointerDown = true;
                    const UIInteractionContext ctx = MakeContext(scene, *target, tree, pointerPx);
                    interactive->OnPointerDown(ctx);
                    return consumed;
                }
            }
        }
        // 非交互控件覆盖在滚动区上时，左键按下由最近的 UIScrollRect 捕获拖拽滚动。
        if (const EntityId scrollId = FindScrollTarget(scene, g_HitChain); !scrollId.IsNull()) {
            g_Pressed = scrollId;
            g_Focused = scrollId;
            g_PointerDown = true;
            return g_PointerOverUI;
        }
        g_Pressed = EntityId{};
        g_Focused = EntityId{};
        g_PointerDown = false;
        return g_PointerOverUI;
    }
    case EventType::MouseButtonReleased: {
        const auto& buttonEvent = static_cast<const MouseButtonReleasedEvent&>(event);
        if (buttonEvent.GetButton() != MouseButton::Left) {
            return g_PointerOverUI;
        }
        if (!g_Pressed.IsNull()) {
            const EntityId pressedId = g_Pressed;
            const bool clicked = (g_Hovered == pressedId);
            g_Pressed = EntityId{};
            g_PointerDown = false;
            if (Entity* target = scene.Find(pressedId); target != nullptr && target->active) {
                if (auto* interactive = target->Get<UIInteractive>();
                    interactive != nullptr && interactive->interactable) {
                    const UIInteractionContext ctx = MakeContext(scene, *target, tree, pointerPx);
                    interactive->OnPointerUp(ctx, clicked);
                } else if (const auto* scroll = target->Get<UIScrollRect>(); scroll != nullptr) {
                    LogScrollOffset(*target, *scroll);
                }
            }
            return true; // 释放事件归 UI（即使指针已滑出元素/视口）
        }
        return g_PointerOverUI;
    }
    case EventType::MouseScrolled: {
        const auto& scrollEvent = static_cast<const MouseScrolledEvent&>(event);
        for (const EntityId& id : g_HitChain) {
            Entity* entity = scene.Find(id);
            if (entity == nullptr || !entity->active) {
                continue;
            }
            auto* scroll = entity->Get<UIScrollRect>();
            if (scroll == nullptr || !scroll->CanScroll()) {
                continue;
            }
            const glm::vec2 delta{scroll->wheelStep * scrollEvent.XOffset(),
                                  scroll->wheelStep * scrollEvent.YOffset()};
            if (scroll->ScrollBy(delta)) {
                LogScrollOffset(*entity, *scroll);
                break; // 只驱动最近一个可滚动层
            }
        }
        return g_PointerOverUI;
    }
    default:
        return false;
    }
}

bool UISystem::IsPointerOverUI() noexcept {
    return g_PointerOverUI;
}

bool UISystem::HasPointerCapture() noexcept {
    return !g_Pressed.IsNull();
}

bool UISystem::IsPointerDown() noexcept {
    return g_PointerDown;
}

bool UISystem::IsHovered(EntityId id) noexcept {
    return !id.IsNull() && id == g_Hovered;
}

bool UISystem::IsPressed(EntityId id) noexcept {
    return !id.IsNull() && id == g_Pressed;
}

bool UISystem::IsFocused(EntityId id) noexcept {
    return !id.IsNull() && id == g_Focused;
}

EntityId UISystem::HoveredEntity() noexcept {
    return g_Hovered;
}

EntityId UISystem::PressedEntity() noexcept {
    return g_Pressed;
}

EntityId UISystem::FocusedEntity() noexcept {
    return g_Focused;
}

const glm::vec2& UISystem::PointerPosition() noexcept {
    return g_PointerPx;
}

const std::vector<EntityId>& UISystem::HitChain() noexcept {
    return g_HitChain;
}

} // namespace gs::gui
