#include "editor/ui/Widgets.h"

#include "imgui.h"

#include "editor/ui/PropertyRegistry.h"

namespace gs::editor::widgets {

bool DragFloatRow(const char* label, float* value, float speed, float min, float max,
                  const char* format) {
    return ImGui::DragFloat(label, value, speed, min, max, format);
}

bool DragFloat2Row(const char* label, float* values, float speed, float min, float max,
                   const char* format) {
    return ImGui::DragFloat2(label, values, speed, min, max, format);
}

bool DragFloat3Row(const char* label, float* values, float speed, float min, float max,
                   const char* format) {
    return ImGui::DragFloat3(label, values, speed, min, max, format);
}

bool DragFloat4Row(const char* label, float* values, float speed, float min, float max,
                   const char* format) {
    return ImGui::DragFloat4(label, values, speed, min, max, format);
}

bool DragIntRow(const char* label, int* value, float speed, int min, int max, const char* format) {
    return ImGui::DragInt(label, value, speed, min, max, format);
}

void HintText(const char* text) {
    ImGui::TextDisabled("%s", text);
}

void TrackEdit(PropertyEditSession* session) {
    if (session != nullptr && ImGui::IsItemDeactivatedAfterEdit()) {
        session->OnFieldCommitted();
    }
}

} // namespace gs::editor::widgets
