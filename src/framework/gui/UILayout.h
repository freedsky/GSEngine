#pragma once

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs::gui {

// UILayout：实体在父 UI 矩形内的锚点布局参数。
//
// 布局解析不依赖 Component::Update（编辑态不跑 Update，Inspector 又是直接写字段、
// 没有脏通知）。每帧由 gui::UpdateLayout / gui::RenderUI 从 UIRoot 自顶向下全量重算一次，
// 结果写进下面的运行时字段；这些字段不进 JSON，也不会触发 Inspector 的字段差异撤销。
class UILayout final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UILayout"; }

    // 锚点（0..1，相对于最近一层「自身带 UILayout 的祖先」矩形；没有则用 UIRoot 画布矩形）。
    // 两轴可独立：相等 = 定点，不等 = 拉伸（语义见 GuiRect.h）。
    glm::vec2 anchorMin{0.0f, 0.0f};
    glm::vec2 anchorMax{0.0f, 0.0f};

    // 四分量按轴语义见 GuiRect.h：定点轴 [左/上, 宽/高]，拉伸轴 [左/上内缩, 右/下内缩]。
    glm::vec4 offset{0.0f, 0.0f, 0.0f, 0.0f};

    // 保留字段：作为将来旋转/缩放/变换手柄的基准点（0..1）。当前轴对齐布局不依赖它。
    glm::vec2 pivot{0.5f, 0.5f};

    // ---- 每帧布局解析结果（运行时，不序列化）----
    Rect worldRect{};
    float rootScale = 1.0f; // 所属 UIRoot 的当前缩放（编辑器 UI 选中框据此换回屏幕像素）
    bool layoutValid = false;
    bool layoutControlled = false; // 由父级 UIStackLayout 接管 offset.x/y
    bool hasClip = false;          // 受祖先 UIScrollRect（或自身视口）裁剪
    Rect clipRect{};               // 生效裁剪矩形（UI 单位，已含滚动位移）

    [[nodiscard]] Rect Resolve(const Rect& parentRect) const;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
