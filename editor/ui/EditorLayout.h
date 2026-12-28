#pragma once

#include "imgui.h"

namespace gs::editor {

// 面板窗口标题常量：DockBuilder 登记、各面板 Begin、视图菜单三处必须用同一个字符串。
inline constexpr const char* kHierarchyWindow = "层级";
inline constexpr const char* kInspectorWindow = "检视";
inline constexpr const char* kSceneViewWindow = "场景视图";
inline constexpr const char* kProjectWindow = "项目";
inline constexpr const char* kConsoleWindow = "控制台";
// 渲染设置浮窗（原「渲染调试」面板 + 场景视图渲染设置行整合）：不参与默认停靠。
inline constexpr const char* kRenderSettingsWindow = "渲染设置";
// 世界面板（M16.5）：不参与默认停靠；默认隐藏，进入世界模式自动打开。
inline constexpr const char* kWorldWindow = "世界";
// 地形面板（M17.3）：不参与默认停靠；默认隐藏，进入世界模式自动打开。
inline constexpr const char* kTerrainWindow = "地形";

// 编辑器默认停靠布局：
//   左：层级   |   右：检视   |   中：场景视图   |   下：项目 + 控制台（同一节点两个 Tab）
// 渲染设置窗口默认浮在主视口右上，可自由拖拽到停靠区外（不进默认停靠节点）。
// 仅在 imgui.ini 里还没有对应节点（首次运行 / ini 被删 / ini 损坏）时用 DockBuilder 构建一次；
// 之后布局完全由 imgui.ini 记住，用户可自由拖拽。
class EditorLayout {
public:
    // 必须在 NewFrame 之后、各面板 Begin 之前调用：内部先提交全屏 DockSpace
    // （把剩余区域作为停靠宿主），并保证默认布局已建立。
    static void DrawDockSpace(ImGuiViewport* viewport);
};

} // namespace gs::editor
