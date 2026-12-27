#pragma once

#include <memory>
#include <string>

#include <glm/glm.hpp>

#include "app/Layer.h"
#include "editor/core/EditorSettings.h"
#include "editor/core/ProjectMode.h"
#include "editor/ui/ConsolePanel.h"
#include "editor/ui/HierarchyPanel.h"
#include "editor/ui/ImGuiBackend.h"
#include "editor/ui/InspectorPanel.h"
#include "editor/ui/ProjectPanel.h"
#include "editor/ui/RenderSettingsPanel.h"
#include "editor/ui/SceneViewPanel.h"

namespace gs::editor {

struct EditorContext;

// 编辑器唯一的 Layer：编排 ImGui 生命周期、持有全部服务（EditorContext）与各面板，
// 并在 OnRender 里完成「场景视图离屏渲染 → 清屏 → ImGui 帧（菜单/状态栏/停靠区/面板）」。
//
// 编辑器宿主不启用虚拟分辨率（AppConfig.virtualWidth/Height = 0）：
// ImGui 直接画窗口默认帧缓冲；场景内容由 SceneViewPanel 自己的离屏 FBO 产出再贴图。
class EditorLayer final : public Layer {
public:
    // initialScenePath 来自命令行 --open=<path>（为空则打开 assets/scenes 第一个场景）。
    // projectMode 来自 --project=<项目根>（M4；active=false 时行为与无项目模式完全一致）。
    explicit EditorLayer(std::string initialScenePath = {}, EditorProjectMode projectMode = {});
    ~EditorLayer() override;

    void OnAttach(EngineContext& ctx) override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;
    bool OnEvent(Event& event) override;

    [[nodiscard]] const char* GetName() const noexcept override { return "EditorLayer"; }

private:
    void SaveSettings();

    ImGuiBackend m_ImGui;
    std::unique_ptr<EditorContext> m_Editor;
    std::string m_InitialScenePath;
    EditorProjectMode m_ProjectMode;
    std::string m_SettingsPath;
    EditorSettings m_Settings;
    bool m_Ready = false;

    // ---- M4.1 输入路由门控 ----
    // 上一帧 ImGui 的捕获状态（OnRender 末尾写入，OnEvent/OnUpdate 读取）。
    bool m_WantCaptureMouse = false;
    bool m_WantCaptureKeyboard = false;
    bool m_WantTextInput = false;
    bool m_ImGuiPopupOpen = false;
    // 上一帧鼠标窗口坐标（MouseMoved 更新；按钮/滚轮事件沿用），用于场景视图坐标映射。
    glm::vec2 m_LastMouseWindowPos{0.0f, 0.0f};
    bool m_HasMouseWindowPos = false;
    // 轮询路径的屏蔽状态不变量：true 表示已调用 input.SetEnabled(false)。
    bool m_InputDisabled = false;
    // 修饰键状态自跟踪（input 被 SetEnabled(false) 后查不到 Ctrl/Shift）。
    bool m_CtrlHeld = false;
    bool m_ShiftHeld = false;

    // ---- 面板（M2：各自独立，只经 EditorContext 协作）----
    HierarchyPanel m_HierarchyPanel;
    InspectorPanel m_InspectorPanel;
    SceneViewPanel m_SceneViewPanel;
    ProjectPanel m_ProjectPanel;
    ConsolePanel m_ConsolePanel;
    RenderSettingsPanel m_RenderSettingsPanel; // M15.6 修订：渲染设置浮窗（设置 → 渲染设置）
};

} // namespace gs::editor
