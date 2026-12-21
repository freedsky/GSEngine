#include "framework/gui/UILayout.h"

#include "framework/Components.h"
#include "framework/gui/GuiRect.h"

namespace gs::gui {

Rect UILayout::Resolve(const Rect& parentRect) const {
    return ResolveRect(anchorMin, anchorMax, offset, parentRect);
}

void UILayout::ToJson(nlohmann::json& out) const {
    const float anchorMinValues[2] = {anchorMin.x, anchorMin.y};
    const float anchorMaxValues[2] = {anchorMax.x, anchorMax.y};
    const float offsetValues[4] = {offset.x, offset.y, offset.z, offset.w};
    const float pivotValues[2] = {pivot.x, pivot.y};
    component_detail::WriteFloats(out, "anchorMin", anchorMinValues, 2);
    component_detail::WriteFloats(out, "anchorMax", anchorMaxValues, 2);
    component_detail::WriteFloats(out, "offset", offsetValues, 4);
    component_detail::WriteFloats(out, "pivot", pivotValues, 2);
}

bool UILayout::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    float anchorMinValues[2] = {anchorMin.x, anchorMin.y};
    if (component_detail::ReadFloats(in, "anchorMin", anchorMinValues, 2)) {
        anchorMin = glm::vec2{anchorMinValues[0], anchorMinValues[1]};
    }
    float anchorMaxValues[2] = {anchorMax.x, anchorMax.y};
    if (component_detail::ReadFloats(in, "anchorMax", anchorMaxValues, 2)) {
        anchorMax = glm::vec2{anchorMaxValues[0], anchorMaxValues[1]};
    }
    float offsetValues[4] = {offset.x, offset.y, offset.z, offset.w};
    if (component_detail::ReadFloats(in, "offset", offsetValues, 4)) {
        offset = glm::vec4{offsetValues[0], offsetValues[1], offsetValues[2], offsetValues[3]};
    }
    float pivotValues[2] = {pivot.x, pivot.y};
    if (component_detail::ReadFloats(in, "pivot", pivotValues, 2)) {
        pivot = glm::vec2{pivotValues[0], pivotValues[1]};
    }
    return true;
}

} // namespace gs::gui
