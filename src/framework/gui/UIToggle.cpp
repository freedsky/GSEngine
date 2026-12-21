#include "framework/gui/UIToggle.h"

#include <algorithm>
#include <vector>

#include "core/Log.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/gui/GuiRender.h"

namespace gs::gui {
namespace {

Entity* FindParentEntity(Scene& scene, const Entity& owner) {
    const Transform* parentTransform = owner.transform.GetParent();
    if (parentTransform == nullptr) {
        return nullptr;
    }
    Entity* parent = nullptr;
    scene.ForEachEntity([&](Entity& candidate) {
        if (parent == nullptr && &candidate.transform == parentTransform) {
            parent = &candidate;
        }
    });
    return parent;
}

Rect ToggleCheckMarkRect(const Rect& rect) noexcept {
    const float inset = std::min(rect.width, rect.height) * 0.28f;
    return Rect{rect.x + inset, rect.y + inset, rect.width - inset * 2.0f,
                rect.height - inset * 2.0f};
}

} // namespace

void UIToggleGroup::ToJson(nlohmann::json& out) const {
    out["allowSwitchOff"] = allowSwitchOff;
}

bool UIToggleGroup::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    component_detail::ReadBool(in, "allowSwitchOff", allowSwitchOff);
    return true;
}

UIToggle::UIToggle() {
    normalColor = glm::vec4{0.22f, 0.27f, 0.34f, 1.0f};
    highlightedColor = glm::vec4{0.30f, 0.37f, 0.46f, 1.0f};
    pressedColor = glm::vec4{0.15f, 0.19f, 0.24f, 1.0f};
    disabledColor = glm::vec4{0.28f, 0.28f, 0.28f, 1.0f};
}

void UIToggle::DrawVisual(GuiRenderContext& ctx, const Rect& rect, const EntityId& id,
                          bool hasGraphic) const {
    if (!ctx.HasRenderer() || rect.IsEmpty()) {
        return;
    }
    u16 markOrder = 0;
    if (!hasGraphic) {
        const u16 baseOrder = ctx.AllocateOrders(isOn ? 2 : 1);
        ctx.SubmitQuad(rect, Rect{0.0f, 0.0f, 1.0f, 1.0f}, nullptr, StateColor(id), baseOrder);
        if (!isOn) {
            return;
        }
        markOrder = static_cast<u16>(baseOrder + 1);
    } else {
        if (!isOn) {
            return;
        }
        markOrder = ctx.AllocateOrders(1);
    }
    ctx.SubmitQuad(ToggleCheckMarkRect(rect), Rect{0.0f, 0.0f, 1.0f, 1.0f}, nullptr,
                   checkColor, markOrder);
}

void UIToggle::OnClick(const UIInteractionContext& ctx) {
    const bool newValue = !isOn;
    Entity* parent = FindParentEntity(ctx.scene, ctx.owner);
    auto* group = parent != nullptr ? parent->Get<UIToggleGroup>() : nullptr;

    if (group != nullptr) {
        if (isOn && !group->allowSwitchOff) {
            GS_LOG_INFO("UI 交互: 开关 '{}' 保持选中（互斥组不允许全部取消）", ctx.owner.name);
            return;
        }
        if (newValue) {
            std::vector<EntityId> siblingsToClear;
            gs::Scene& scene = ctx.scene;
            scene.ForEachEntity([&](Entity& candidate) {
                if (&candidate == &ctx.owner ||
                    candidate.transform.GetParent() != &parent->transform) {
                    return;
                }
                if (auto* other = candidate.Get<UIToggle>(); other != nullptr && other->isOn) {
                    siblingsToClear.push_back(candidate.id);
                }
            });
            for (const EntityId siblingId : siblingsToClear) {
                Entity* sibling = scene.Find(siblingId);
                if (sibling == nullptr) {
                    continue;
                }
                auto* other = sibling->Get<UIToggle>();
                if (other == nullptr) {
                    continue;
                }
                other->isOn = false;
                GS_LOG_INFO("UI 交互: 开关 '{}' 关闭（互斥组 '{}'）", sibling->name,
                            parent->name);
                if (other->onValueChanged) {
                    other->onValueChanged(false);
                }
            }
        }
    }

    isOn = newValue;
    GS_LOG_INFO("UI 交互: 开关 '{}' = {}", ctx.owner.name, isOn ? "开" : "关");
    if (onValueChanged) {
        onValueChanged(isOn);
    }
}

void UIToggle::ToJson(nlohmann::json& out) const {
    UIInteractive::ToJson(out);
    out["isOn"] = isOn;
    component_detail::WriteColor(out, "checkColor", checkColor);
}

bool UIToggle::FromJson(const nlohmann::json& in) {
    if (!UIInteractive::FromJson(in)) {
        return false;
    }
    component_detail::ReadBool(in, "isOn", isOn);
    component_detail::ReadColor(in, "checkColor", checkColor);
    return true;
}

} // namespace gs::gui
