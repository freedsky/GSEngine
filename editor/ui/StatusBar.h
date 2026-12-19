#pragma once

namespace gs::editor {

struct EditorContext;

// 底部状态栏（固定高度、不可关闭、不参与停靠）：
// fps / 当前图形后端 / 渲染目标尺寸 / 就绪状态。
// M2 起追加场景路径与 Dirty 标记，M3 起追加播放状态与选中实体名。
class StatusBar {
public:
    static void Draw(const EditorContext& ctx);
};

} // namespace gs::editor
