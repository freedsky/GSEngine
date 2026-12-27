#pragma once

namespace gs::editor {

struct EditorContext;
class SceneViewPanel;

// 渲染设置浮窗（M15.6 修订）：独立窗口 kRenderSettingsWindow，由顶栏「设置 → 渲染设置」开关。
// 整合渲染相关的全部调试设置与统计：
//   - 调试视图六档单选（RenderDebugView，与 SceneViewPanel 共用状态）；
//   - 阴影设置（级联距离 / 切分 λ / 混合带 / 三项 bias / Shadow 调试 / 级联分界带）；
//   - 后处理链设置（总开关 / MSAA / Bloom·Tonemap·调色·FXAA 开关与参数）；
//   - 最近一帧 3D 渲染统计（逐 pass GPU 计时、draw call / 三角面 / 实例化 / 选光拆分 /
//     遮罩与半透明 / 阴影预通道 / 后处理 pass / 管线缓存 / UBO 上传字节）。
// 窗口不参与默认 DockBuilder 停靠：默认以浮动窗口出现在主视口右侧，可自由拖拽到停靠区外
// （imgui.ini 记住位置；如用户主动拖入停靠区也可停靠）。
// 只读写 SceneViewPanel 暴露的设置与 Stats()；不修改场景数据、不直接碰 GPU。
class RenderSettingsPanel {
public:
    void Draw(EditorContext& ctx, SceneViewPanel& sceneView);
};

} // namespace gs::editor
