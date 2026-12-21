#pragma once

#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs::gui {

enum class UIStackDirection : u8 {
    Vertical = 0,
    Horizontal = 1,
};

// 九宫格式对齐：水平方向 left/center/right，垂直方向 upper/middle/lower。
enum class UIStackAlignment : u8 {
    UpperLeft = 0,
    UpperCenter,
    UpperRight,
    MiddleLeft,
    MiddleCenter,
    MiddleRight,
    LowerLeft,
    LowerCenter,
    LowerRight,
};

[[nodiscard]] const char* UIStackDirectionToString(UIStackDirection direction) noexcept;
[[nodiscard]] bool ParseUIStackDirection(std::string_view text, UIStackDirection& out) noexcept;
[[nodiscard]] const char* UIStackAlignmentToString(UIStackAlignment alignment) noexcept;
[[nodiscard]] bool ParseUIStackAlignment(std::string_view text, UIStackAlignment& out) noexcept;

// UIStackLayout：横/纵向排布组。
//
// 只重排直接子实体中「两轴都是定点锚（固定尺寸）」的 UI 实体：按子序与 spacing
// 改写子 UILayout.offset.x/y，保持子实体自身锚点与宽/高不变；拉伸子元素跳过并交给
// 原有锚点布局。结果在每帧全量布局时重新计算，因此不需要把计算结果写回场景。
class UIStackLayout final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIStackLayout"; }

    UIStackDirection direction = UIStackDirection::Vertical;
    float spacing = 0.0f;
    glm::vec4 padding{0.0f, 0.0f, 0.0f, 0.0f}; // 左 / 上 / 右 / 下（UI 单位）
    UIStackAlignment childAlignment = UIStackAlignment::UpperLeft;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
