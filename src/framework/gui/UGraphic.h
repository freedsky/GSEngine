#pragma once

#include <string_view>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "framework/Component.h"

namespace gs::gui {

struct GuiRenderContext;

// UGraphic：UI 可视元素的抽象基类（不注册到序列化表，只注册具体子类）。
//
// 渲染由 gui::RenderUI 主动驱动（父先子后），所以这里不需要 Component::Update。
// 子类只负责“拿到已解析的 UI 矩形后怎么画”，不关心锚点/层级/相机。
class UGraphic : public Component {
public:
    // 通用染色/透明度：UIImage 作为贴图或纯色块的 tint，UIText 作为文字颜色。
    glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};

    virtual void Draw(GuiRenderContext& ctx, const Rect& rect) const = 0;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
