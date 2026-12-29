#pragma once

namespace gs::editor {

struct EditorContext;

// R2.4 流送调试浮窗（菜单「调试 → 流送」开关；默认隐藏，不随打开世界自动弹出）。
//
// 内容：
//   - cell 状态网格：每格一格，四态色（灰=未加载 / 黄=加载挂载中 / 绿=已挂载 / 橙=卸载中），
//     白框=常驻(pin)、角标=脏、蓝框=锚点 cell；悬停看坐标/状态/环距离/常驻/脏；
//   - 流送统计：各态计数、队列深度、本帧/峰值/累计预算消费、运行态 cell 与实体数；
//   - 流送参数：加载环/卸载环/延迟/三预算滑条 + 保守/默认/激进三档预设，改动实时 SetConfig
//     并回写 EditorContext::worldStreamConfig（OnDetach 持久化到 editor.settings.json）；
//   - 非世界模式时显示入口提示（world.open / 文件 → 打开世界…）。
//
// 只经 EditorContext 读写 WorldHost，不直接碰场景或图形后端。
class WorldPanel {
public:
    void Draw(EditorContext& ctx);

private:
    bool m_ConfigLogPending = false; // 滑条拖动结束（松开）后再记一条参数更新日志
};

} // namespace gs::editor
