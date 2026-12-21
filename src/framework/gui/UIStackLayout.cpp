#include "framework/gui/UIStackLayout.h"

#include "framework/Components.h"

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

} // namespace gs::gui
