#pragma once

// ---- UiSelfTest（P3 UI 改进无头自测）-----------------------------------------
// 覆盖 Camera3D 反投影/屏幕射线、统一 UI 命中链（Overlay 优先 + 世界画布射线/平面）、
// UISystem 世界指针交互、创建入口/模式切换、Screen Space-Camera 解算与序列化等。
// 纯 CPU、不建窗、不依赖图形设备。
//
// 入口：GSEngineEditor.exe --selftest=ui（或 --selftest=all）。

namespace gs::editor {

[[nodiscard]] int RunUiSelfTest();

} // namespace gs::editor
