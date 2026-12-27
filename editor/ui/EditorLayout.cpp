#include "editor/ui/EditorLayout.h"

// DockBuilder* 与 ImHashStr 属于 imgui 内部 API（只在本文件使用）。
// 升级 imgui 版本时需要复核这些签名（方案书 §11 风险 28）。
#include "imgui_internal.h"

#include "core/Log.h"

namespace gs::editor {
namespace {

// 固定 Dockspace ID：不依赖"当前窗口/当前帧"，DockBuilder 与 DockSpaceOverViewport 共用。
// 不能传 0 给 DockSpaceOverViewport 再另算一个 ID，否则两边对不上。
ImGuiID DockspaceId() {
    return ImHashStr("GSEngineEditorDockSpace");
}

void BuildDefaultLayout(ImGuiID dockspaceId, const ImGuiViewport* viewport) {
    ImGui::DockBuilderRemoveNode(dockspaceId);
    ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);

    // 尺寸给兜底：首帧/最小化时 WorkSize 可能接近 0，分割比例会不可靠。
    const float width = viewport->WorkSize.x > 1.0f ? viewport->WorkSize.x : 1600.0f;
    const float height = viewport->WorkSize.y > 1.0f ? viewport->WorkSize.y : 900.0f;
    ImGui::DockBuilderSetNodeSize(dockspaceId, ImVec2(width, height));

    // 依次切出左、右、下三块，剩下的 center 留给场景视图。
    // 每次 SplitNode 后 center 会被改写成"另一侧"的新节点，所以要传 &center。
    ImGuiID center = dockspaceId;
    const ImGuiID left =
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.20f, nullptr, &center);
    const ImGuiID right =
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.24f, nullptr, &center);
    const ImGuiID bottom =
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.28f, nullptr, &center);

    ImGui::DockBuilderDockWindow(kHierarchyWindow, left);
    ImGui::DockBuilderDockWindow(kInspectorWindow, right);
    ImGui::DockBuilderDockWindow(kSceneViewWindow, center);
    // 项目 / 控制台停进底部节点：自动成为同一节点的两个 Tab。
    ImGui::DockBuilderDockWindow(kProjectWindow, bottom);
    ImGui::DockBuilderDockWindow(kConsoleWindow, bottom);
    // 渲染设置窗口（kRenderSettingsWindow）刻意不登记停靠：默认是浮动窗口，可拖到外面。

    ImGui::DockBuilderFinish(dockspaceId);
    GS_LOG_INFO("编辑器默认布局已构建（首次运行或 imgui.ini 中没有布局）");
}

} // namespace

void EditorLayout::DrawDockSpace(ImGuiViewport* viewport) {
    const ImGuiID dockspaceId = DockspaceId();

    // ini 里没有该节点（首次运行 / 被删除 / 解析后丢失）→ 构建默认布局。
    // 注意 DockBuilder* 必须在 DockSpace 提交之前调用。
    if (ImGui::DockBuilderGetNode(dockspaceId) == nullptr) {
        BuildDefaultLayout(dockspaceId, viewport);
    }

    ImGui::DockSpaceOverViewport(dockspaceId, viewport, ImGuiDockNodeFlags_None);
}

} // namespace gs::editor
