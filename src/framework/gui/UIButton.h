#pragma once

#include <functional>
#include <string>
#include <string_view>

#include "framework/gui/UIInteractive.h"

namespace gs::gui {

// UIButton：颜色块按钮 + 点击回调。
//
// onClick 回调由代码注册，不序列化；JSON 保留 "onClick" 空占位（便于后续脚本/反射）。
// 实体若同时挂 UIImage，则用状态色给底图染色；否则由本组件自绘状态色块。
class UIButton final : public UIInteractive {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIButton"; }

    std::function<void()> onClick; // 运行时回调，不序列化
    std::string onClickEvent;      // JSON 占位字段（当前恒为空串）

    void DrawVisual(GuiRenderContext& ctx, const Rect& rect, const EntityId& id,
                    bool hasGraphic) const override;
    void OnClick(const UIInteractionContext& ctx) override;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
