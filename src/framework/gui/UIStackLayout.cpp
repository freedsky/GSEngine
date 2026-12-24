#include "framework/gui/UIStackLayout.h"

#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/gui/GuiRender.h"
#include "framework/gui/UGraphic.h"

namespace gs::gui {

const char* UIStackDirectionToString(UIStackDirection direction) noexcept {
    switch (direction) {
    case UIStackDirection::Horizontal:
        return "horizontal";
    case UIStackDirection::Vertical:
    default:
        return "vertical";
    }
}

bool ParseUIStackDirection(std::string_view text, UIStackDirection& out) noexcept {
    if (text == "vertical" || text == "v") {
        out = UIStackDirection::Vertical;
        return true;
    }
    if (text == "horizontal" || text == "h") {
        out = UIStackDirection::Horizontal;
        return true;
    }
    return false;
}

const char* UIStackAlignmentToString(UIStackAlignment alignment) noexcept {
    switch (alignment) {
    case UIStackAlignment::UpperCenter:
        return "upperCenter";
    case UIStackAlignment::UpperRight:
        return "upperRight";
    case UIStackAlignment::MiddleLeft:
        return "middleLeft";
    case UIStackAlignment::MiddleCenter:
        return "middleCenter";
    case UIStackAlignment::MiddleRight:
        return "middleRight";
    case UIStackAlignment::LowerLeft:
        return "lowerLeft";
    case UIStackAlignment::LowerCenter:
        return "lowerCenter";
    case UIStackAlignment::LowerRight:
        return "lowerRight";
    case UIStackAlignment::UpperLeft:
    default:
        return "upperLeft";
    }
}

bool ParseUIStackAlignment(std::string_view text, UIStackAlignment& out) noexcept {
    if (text == "upperLeft" || text == "topLeft") {
        out = UIStackAlignment::UpperLeft;
        return true;
    }
    if (text == "upperCenter" || text == "topCenter") {
        out = UIStackAlignment::UpperCenter;
        return true;
    }
    if (text == "upperRight" || text == "topRight") {
        out = UIStackAlignment::UpperRight;
        return true;
    }
    if (text == "middleLeft") {
        out = UIStackAlignment::MiddleLeft;
        return true;
    }
    if (text == "middleCenter" || text == "center") {
        out = UIStackAlignment::MiddleCenter;
        return true;
    }
    if (text == "middleRight") {
        out = UIStackAlignment::MiddleRight;
        return true;
    }
    if (text == "lowerLeft" || text == "bottomLeft") {
        out = UIStackAlignment::LowerLeft;
        return true;
    }
    if (text == "lowerCenter" || text == "bottomCenter") {
        out = UIStackAlignment::LowerCenter;
        return true;
    }
    if (text == "lowerRight" || text == "bottomRight") {
        out = UIStackAlignment::LowerRight;
        return true;
    }
    return false;
}

void UIStackLayout::ToJson(nlohmann::json& out) const {
    out["direction"] = UIStackDirectionToString(direction);
    out["spacing"] = spacing;
    const float paddingValues[4] = {padding.x, padding.y, padding.z, padding.w};
    component_detail::WriteFloats(out, "padding", paddingValues, 4);
    out["childAlignment"] = UIStackAlignmentToString(childAlignment);
}

bool UIStackLayout::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    if (const auto it = in.find("direction"); it != in.end() && it->is_string()) {
        UIStackDirection parsed = direction;
        if (ParseUIStackDirection(it->get<std::string>(), parsed)) {
            direction = parsed;
        }
    }
    component_detail::ReadFloat(in, "spacing", spacing);
    float paddingValues[4] = {padding.x, padding.y, padding.z, padding.w};
    if (component_detail::ReadFloats(in, "padding", paddingValues, 4)) {
        padding = glm::vec4{paddingValues[0], paddingValues[1], paddingValues[2], paddingValues[3]};
    }
    if (const auto it = in.find("childAlignment"); it != in.end() && it->is_string()) {
        UIStackAlignment parsed = childAlignment;
        if (ParseUIStackAlignment(it->get<std::string>(), parsed)) {
            childAlignment = parsed;
        }
    }
    return true;
}

const char* UIGridConstraintToString(UIGridConstraint c) noexcept {
    switch (c) {
    case UIGridConstraint::FixedColumns:
        return "fixedColumns";
    case UIGridConstraint::FixedRows:
        return "fixedRows";
    case UIGridConstraint::Flexible:
    default:
        return "flexible";
    }
}

bool ParseUIGridConstraint(std::string_view text, UIGridConstraint& out) noexcept {
    if (text == "flexible" || text == "auto") {
        out = UIGridConstraint::Flexible;
        return true;
    }
    if (text == "fixedColumns" || text == "columns") {
        out = UIGridConstraint::FixedColumns;
        return true;
    }
    if (text == "fixedRows" || text == "rows") {
        out = UIGridConstraint::FixedRows;
        return true;
    }
    return false;
}

void UIGridLayout::ToJson(nlohmann::json& out) const {
    const float cellValues[2] = {cellSize.x, cellSize.y};
    component_detail::WriteFloats(out, "cellSize", cellValues, 2);
    const float spacingValues[2] = {spacing.x, spacing.y};
    component_detail::WriteFloats(out, "spacing", spacingValues, 2);
    const float paddingValues[4] = {padding.x, padding.y, padding.z, padding.w};
    component_detail::WriteFloats(out, "padding", paddingValues, 4);
    out["constraint"] = UIGridConstraintToString(constraint);
    out["count"] = count;
    out["childAlignment"] = UIStackAlignmentToString(childAlignment);
}

bool UIGridLayout::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    float cellValues[2] = {cellSize.x, cellSize.y};
    if (component_detail::ReadFloats(in, "cellSize", cellValues, 2)) {
        cellSize = glm::vec2{cellValues[0], cellValues[1]};
    }
    float spacingValues[2] = {spacing.x, spacing.y};
    if (component_detail::ReadFloats(in, "spacing", spacingValues, 2)) {
        spacing = glm::vec2{spacingValues[0], spacingValues[1]};
    }
    float paddingValues[4] = {padding.x, padding.y, padding.z, padding.w};
    if (component_detail::ReadFloats(in, "padding", paddingValues, 4)) {
        padding = glm::vec4{paddingValues[0], paddingValues[1], paddingValues[2], paddingValues[3]};
    }
    if (const auto it = in.find("constraint"); it != in.end() && it->is_string()) {
        UIGridConstraint parsed = constraint;
        if (ParseUIGridConstraint(it->get<std::string>(), parsed)) {
            constraint = parsed;
        }
    }
    component_detail::ReadInt(in, "count", count);
    if (const auto it = in.find("childAlignment"); it != in.end() && it->is_string()) {
        UIStackAlignment parsed = childAlignment;
        if (ParseUIStackAlignment(it->get<std::string>(), parsed)) {
            childAlignment = parsed;
        }
    }
    return true;
}

const char* UIContentFitModeToString(UIContentFitMode m) noexcept {
    switch (m) {
    case UIContentFitMode::MinSize:
        return "minSize";
    case UIContentFitMode::PreferredSize:
        return "preferredSize";
    case UIContentFitMode::Unconstrained:
    default:
        return "unconstrained";
    }
}

bool ParseUIContentFitMode(std::string_view text, UIContentFitMode& out) noexcept {
    if (text == "unconstrained" || text == "none") {
        out = UIContentFitMode::Unconstrained;
        return true;
    }
    if (text == "minSize" || text == "min") {
        out = UIContentFitMode::MinSize;
        return true;
    }
    if (text == "preferredSize" || text == "preferred") {
        out = UIContentFitMode::PreferredSize;
        return true;
    }
    return false;
}

void UIContentSizeFitter::ToJson(nlohmann::json& out) const {
    out["horizontalFit"] = UIContentFitModeToString(horizontalFit);
    out["verticalFit"] = UIContentFitModeToString(verticalFit);
}

bool UIContentSizeFitter::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    if (const auto it = in.find("horizontalFit"); it != in.end() && it->is_string()) {
        UIContentFitMode parsed = horizontalFit;
        if (ParseUIContentFitMode(it->get<std::string>(), parsed)) {
            horizontalFit = parsed;
        }
    }
    if (const auto it = in.find("verticalFit"); it != in.end() && it->is_string()) {
        UIContentFitMode parsed = verticalFit;
        if (ParseUIContentFitMode(it->get<std::string>(), parsed)) {
            verticalFit = parsed;
        }
    }
    return true;
}

void UIRectMask::ToJson(nlohmann::json& out) const {
    out["showMaskGraphic"] = showMaskGraphic;
}

bool UIRectMask::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    component_detail::ReadBool(in, "showMaskGraphic", showMaskGraphic);
    return true;
}

void UIShadow::DrawBehind(GuiRenderContext& ctx, Entity& entity, const Rect& rect) const {
    auto* graphic = entity.Get<UGraphic>();
    if (graphic == nullptr) {
        return;
    }
    const glm::vec4 saved = graphic->color;
    graphic->color = color;
    graphic->Draw(ctx, Rect{rect.x + offset.x, rect.y + offset.y, rect.width, rect.height});
    graphic->color = saved;
}

void UIShadow::ToJson(nlohmann::json& out) const {
    const float off[2] = {offset.x, offset.y};
    component_detail::WriteFloats(out, "offset", off, 2);
    component_detail::WriteColor(out, "color", color);
}

bool UIShadow::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    float off[2] = {offset.x, offset.y};
    if (component_detail::ReadFloats(in, "offset", off, 2)) {
        offset = glm::vec2{off[0], off[1]};
    }
    component_detail::ReadColor(in, "color", color);
    return true;
}

void UIOutline::DrawBehind(GuiRenderContext& ctx, Entity& entity, const Rect& rect) const {
    auto* graphic = entity.Get<UGraphic>();
    if (graphic == nullptr) {
        return;
    }
    const glm::vec4 saved = graphic->color;
    graphic->color = color;
    const float t = thickness;
    const glm::vec2 offs[4] = {{-t, 0.0f}, {t, 0.0f}, {0.0f, -t}, {0.0f, t}};
    for (const glm::vec2& o : offs) {
        graphic->Draw(ctx, Rect{rect.x + o.x, rect.y + o.y, rect.width, rect.height});
    }
    graphic->color = saved;
}

void UIOutline::ToJson(nlohmann::json& out) const {
    out["thickness"] = thickness;
    component_detail::WriteColor(out, "color", color);
}

bool UIOutline::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    component_detail::ReadFloat(in, "thickness", thickness);
    component_detail::ReadColor(in, "color", color);
    return true;
}

} // namespace gs::gui
