#pragma once

namespace gs::editor {
class PropertyEditSession;
}

namespace gs::editor::widgets {

// Inspector / 面板复用的小控件封装：统一调用约定，避免各处重复写 ImGui 样板。
// 只做转发与展示，不引入任何状态。

bool DragFloat2Row(const char* label, float* values, float speed = 1.0f, float min = 0.0f,
                   float max = 0.0f, const char* format = "%.2f");
bool DragFloat3Row(const char* label, float* values, float speed = 1.0f, float min = 0.0f,
                   float max = 0.0f, const char* format = "%.2f");
bool DragFloat4Row(const char* label, float* values, float speed = 1.0f, float min = 0.0f,
                   float max = 0.0f, const char* format = "%.2f");
bool DragIntRow(const char* label, int* value, float speed = 1.0f, int min = 0, int max = 0,
                const char* format = "%d");
bool DragFloatRow(const char* label, float* value, float speed = 1.0f, float min = 0.0f,
                  float max = 0.0f, const char* format = "%.2f");

// 灰色提示文本（"未选中 / 占位说明"统一视觉）。
void HintText(const char* text);

// 在可编辑控件（Drag* / ColorEdit / Checkbox / InputText / Button 等）画完后**立即**调用：
// 若该控件本帧编辑结束（松开鼠标 / 失焦 / 回车），通知编辑会话提交一条撤销记录。
// session 为空（只读态 / 无会话）时是空操作。Inspector 的字段绘制器统一在控件后调用它。
void TrackEdit(PropertyEditSession* session);

} // namespace gs::editor::widgets
