#pragma once

#include <string_view>

// ---- WorldSelfTest（M16 世界数据地基自测）---------------------------------
// 纯 CPU、不建窗、不依赖图形设备：`GSEngineEditor.exe --selftest=world` 入口调用。
// 返回失败断言数（0 = 全部通过）。

namespace gs::editor {

[[nodiscard]] int RunWorldSelfTest();

} // namespace gs::editor
