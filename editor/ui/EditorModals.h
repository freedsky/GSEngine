#pragma once

namespace gs::editor {

struct EditorContext;

// 编辑器模态框（M3.5）：
//   - 「未保存修改，放弃并新建？」确认（ctx.requestNewConfirm）
//   - 「另存为」输入框（ctx.requestSaveAs）：输入文件名/路径，自动补 .scene，显示目标绝对路径
// 只在 EditorModals 内部 OpenPopup / BeginPopupModal（同一 ID 栈），菜单与动作层只置请求标志。
// 每帧在面板绘制之后、EndFrame 之前调用（根 ID 栈，无激活窗口）。
class EditorModals {
public:
    static void Draw(EditorContext& ctx);
};

} // namespace gs::editor
