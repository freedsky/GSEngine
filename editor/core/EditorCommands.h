#pragma once

namespace gs::editor {

struct EditorContext;

// 注册编辑器自带的控制台命令：
//   edit.open / edit.new / edit.reload / edit.save / edit.saveas  （场景文件）
//   edit.undo / edit.redo / edit.create / edit.delete / edit.dup / edit.rename / edit.select（编辑）
//   play / pause / resume / step / stop（播放模式）
//   physics.dump / physics.toggle / physics.gravity（物理诊断与调参，M9.7）
//   scene / quit（诊断与退出）
// 引擎内置的 help / clear 随 gs::Console 构造即存在；prof 由
// RegisterProfilerCommands 单独注册（EditorLayer::OnAttach 里调用）。
// 注意：AppCommands（targetfps）依赖 Application&，编辑器只拿到 EngineContext，不注册。
// 所有会改场景的命令都走 EditorActions（与菜单/面板同一套撤销与 Dirty 语义）。
void RegisterEditorCommands(EditorContext& ctx);

} // namespace gs::editor
