#pragma once

namespace gs::editor {

struct EditorContext;

// 顶部工具栏（M4.3）：菜单栏下方的一条 Viewport Side Bar。
//   新建 / 打开 / 保存 | 播放 / 暂停 / 单步 / 停止 | 场景与状态文字
// 按钮全部走 EditorActions 动作表（与菜单、快捷键同一实现与可用条件）。
class Toolbar {
public:
    static void Draw(EditorContext& ctx);
};

} // namespace gs::editor
