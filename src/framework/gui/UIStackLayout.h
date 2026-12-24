#pragma once

#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {
class Entity;
} // namespace gs

namespace gs::gui {

class UGraphic;
struct GuiRenderContext;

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

// 网格约束（P2-E2）。Flexible=按父宽自动列数；FixedColumns=固定列数；FixedRows=固定行数。
enum class UIGridConstraint : u8 {
    Flexible = 0,
    FixedColumns = 1,
    FixedRows = 2,
};
[[nodiscard]] const char* UIGridConstraintToString(UIGridConstraint c) noexcept;
[[nodiscard]] bool ParseUIGridConstraint(std::string_view text, UIGridConstraint& out) noexcept;

// UIGridLayout：网格排布组（仿 UIStackLayout 语义，只重排两轴皆定点锚的固定尺寸子元素）。
// 单元格尺寸 cellSize；子元素在其单元格内按 childAlignment 对齐；块整体在内容区内按同一对齐放置。
class UIGridLayout final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIGridLayout"; }

    glm::vec2 cellSize{64.0f, 64.0f};
    glm::vec2 spacing{0.0f, 0.0f};
    glm::vec4 padding{0.0f, 0.0f, 0.0f, 0.0f}; // 左/上/右/下（UI 单位）
    UIGridConstraint constraint = UIGridConstraint::Flexible;
    int count = 1; // FixedColumns=列数；FixedRows=行数
    UIStackAlignment childAlignment = UIStackAlignment::UpperLeft;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

// 尺寸自适应模式（P2-E2 ContentSizeFitter）。
enum class UIContentFitMode : u8 {
    Unconstrained = 0, // 不约束该轴
    MinSize = 1,
    PreferredSize = 2,
};
[[nodiscard]] const char* UIContentFitModeToString(UIContentFitMode m) noexcept;
[[nodiscard]] bool ParseUIContentFitMode(std::string_view text, UIContentFitMode& out) noexcept;

// UIContentSizeFitter：按“内容首选尺寸”改写自身 UILayout 在该轴上的尺寸（offset.z/w）。
// 仅对“定点锚”的轴生效；内容来源：UIText→TextRenderer::Measure；UIGridLayout/UIStackLayout→按子项尺寸推算。
class UIContentSizeFitter final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return "UIContentSizeFitter";
    }

    UIContentFitMode horizontalFit = UIContentFitMode::Unconstrained;
    UIContentFitMode verticalFit = UIContentFitMode::Unconstrained;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

// UIRectMask（P2-E3）：矩形裁剪组件。挂载实体的 UILayout 矩形即裁剪窗口，后代按此裁剪（CPU，
// 复用 UIScrollRect 的同一 clipper）。showMaskGraphic=false 时该实体自身图形不绘制（纯遮罩）。
class UIRectMask final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIRectMask"; }

    bool showMaskGraphic = true;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

// UGraphicEffect（P2-E3）：图形装饰器基类（不注册序列化，只注册具体子类）。
// 在主体图形之前，对同实体的 UGraphic 做“偏移重复绘制”（CPU，不改着色器）。
class UGraphicEffect : public Component {
public:
    virtual void DrawBehind(GuiRenderContext& ctx, Entity& entity, const Rect& rect) const = 0;
};

// UIShadow：偏移一次、加深色绘制（阴影）。
class UIShadow final : public UGraphicEffect {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIShadow"; }
    glm::vec2 offset{2.0f, 2.0f};
    glm::vec4 color{0.0f, 0.0f, 0.0f, 0.5f};
    void DrawBehind(GuiRenderContext& ctx, Entity& entity, const Rect& rect) const override;
    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

// UIOutline：四向（或八向）偏移、以描边色重复绘制（描边）。
class UIOutline final : public UGraphicEffect {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIOutline"; }
    float thickness = 1.0f;
    glm::vec4 color{0.0f, 0.0f, 0.0f, 1.0f};
    void DrawBehind(GuiRenderContext& ctx, Entity& entity, const Rect& rect) const override;
    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
