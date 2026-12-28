#pragma once

#include <cstddef>

// ---- StreamSelfTest（M16.2 流送核心自测）-----------------------------------
// 纯 CPU、不建窗、不依赖图形设备：`GSEngineEditor.exe --selftest=stream` 入口调用。
// 覆盖 StreamScheduler（六态/迟滞/延迟/冷却/三预算）、CellIO（稳定回传/Shutdown）、
// WorldHost（直线穿越 128 m 挂载卸载集合与不变量）。
// 返回失败断言数（0 = 全部通过）。

namespace gs::editor {

[[nodiscard]] int RunStreamSelfTest();

} // namespace gs::editor
