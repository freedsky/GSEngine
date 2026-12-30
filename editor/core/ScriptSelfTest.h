#pragma once

// ---- ScriptSelfTest（S1 脚本系统接缝无头自测）--------------------------------
// 覆盖 ScriptComponent 序列化往返/非法数据、ScriptSystem 空宿主无副作用与
// 场景钩子、跨界函数表骨架。纯 CPU、不建窗、不依赖图形设备与托管运行时。
//
// 入口：GSEngineEditor.exe --selftest=script（或 --selftest=all）。

namespace gs::editor {

[[nodiscard]] int RunScriptSelfTest();

} // namespace gs::editor
