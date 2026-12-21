#include "framework/gui/UGraphic.h"

#include "framework/Components.h"

namespace gs::gui {

void UGraphic::ToJson(nlohmann::json& out) const {
    component_detail::WriteColor(out, "color", color);
}

bool UGraphic::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    component_detail::ReadColor(in, "color", color);
    return true;
}

} // namespace gs::gui
