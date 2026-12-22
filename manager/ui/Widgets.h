#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "manager/ui/ManagerState.h"

namespace gs::manager::widgets {

// 灰色提示文本（统一视觉）。
void HintText(const char* text);

// 标签 + 单行输入框（占满剩余宽度）。返回本帧内容是否被编辑。
bool PathInput(const char* label, char* buffer, std::size_t size, float inputWidth = 0.0f);

// 文件大小格式化：B / KB / MB / GB。
[[nodiscard]] std::string FormatBytes(std::uint64_t bytes);

// 确认 / 关于模态框（由 ManagerLayer 在所有页签之后调用一次）。
void DrawModals(UiState& ui, const ManagerActions& actions);

} // namespace gs::manager::widgets
