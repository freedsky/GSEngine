#pragma once

namespace gs::editor {

struct EditorContext;

// 顶部主菜单栏：文件 / 编辑 / 视图 / 帮助。
// M1 只放占位项（禁用态）；「退出」与「视图」面板开关已可用。
// M4 起与工具栏、快捷键共用同一张动作表（EditorActions）。
class MainMenuBar {
public:
    static void Draw(EditorContext& ctx);
};

} // namespace gs::editor
