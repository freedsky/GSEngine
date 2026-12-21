#include "framework/gui/UIButton.h"

#include "core/Log.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/gui/GuiRender.h"

namespace gs::gui {

void UIButton::DrawVisual(GuiRenderContext& ctx, const Rect& rect, const EntityId& id,
                          bool hasGraphic) const {
    if (hasGraphic || !ctx.HasRenderer() || rect.IsEmpty()) {
        return;
    }
    const u16 order = ctx.AllocateOrders(1);
    ctx.SubmitQuad(rect, Rect{0.0f, 0.0f, 1.0f, 1.0f}, nullptr, StateColor(id), order);
}

void UIButton::OnClick(const UIInteractionContext& ctx) {
    GS_LOG_INFO("UI 交互: 按钮 '{}' 点击", ctx.owner.name);
    if (onClick) {
        onClick();
    }
}

void UIButton::ToJson(nlohmann::json& out) const {
    UIInteractive::ToJson(out);
    out["onClick"] = onClickEvent;
}

bool UIButton::FromJson(const nlohmann::json& in) {
    if (!UIInteractive::FromJson(in)) {
        return false;
    }
    component_detail::ReadString(in, "onClick", onClickEvent);
    return true;
}

} // namespace gs::gui
