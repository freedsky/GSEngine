#include "framework/gui/UIScrollRect.h"

#include <algorithm>
#include <cmath>

#include "framework/Components.h"

namespace gs::gui {

bool UIScrollRect::CanScroll() const noexcept {
    const bool xCan = horizontal && maxOffset.x - minOffset.x > 0.0001f;
    const bool yCan = vertical && maxOffset.y - minOffset.y > 0.0001f;
    return xCan || yCan;
}

bool UIScrollRect::ScrollBy(const glm::vec2& deltaUi) noexcept {
    glm::vec2 next = scrollOffset + deltaUi;
    if (horizontal) {
        next.x = std::clamp(next.x, minOffset.x, maxOffset.x);
    } else {
        next.x = 0.0f;
    }
    if (vertical) {
        next.y = std::clamp(next.y, minOffset.y, maxOffset.y);
    } else {
        next.y = 0.0f;
    }
    if (next.x == scrollOffset.x && next.y == scrollOffset.y) {
        return false;
    }
    scrollOffset = next;
    return true;
}

void UIScrollRect::ToJson(nlohmann::json& out) const {
    out["horizontal"] = horizontal;
    out["vertical"] = vertical;
    out["wheelStep"] = wheelStep;
}

bool UIScrollRect::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    component_detail::ReadBool(in, "horizontal", horizontal);
    component_detail::ReadBool(in, "vertical", vertical);
    if (float step = wheelStep; component_detail::ReadFloat(in, "wheelStep", step)) {
        wheelStep = std::max(0.0f, step);
    }
    return true;
}

} // namespace gs::gui
