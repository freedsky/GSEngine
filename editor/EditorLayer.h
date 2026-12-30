#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "app/Layer.h"
#include "editor/core/EditorSettings.h"
#include "editor/core/ProjectMode.h"
#include "editor/core/RenderCheck.h"
#include "editor/core/ScriptHotReload.h"
#include "editor/ui/ConsolePanel.h"
#include "editor/ui/HierarchyPanel.h"
#include "editor/ui/ImGuiBackend.h"
#include "editor/ui/InspectorPanel.h"
#include "editor/ui/ProjectPanel.h"
#include "editor/ui/RenderSettingsPanel.h"
#include "editor/ui/SceneViewPanel.h"
#include "editor/ui/TerrainPanel.h"
#include "editor/ui/WorldPanel.h"

namespace gs {
class TerrainSystem;
class WorldHost;
}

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
    // initialWorldPath 来自 --world=<path>（M16.4：直接进入世界编辑模式，优先于 --open）。
    // projectMode 来自 --project=<项目根>（M4；active=false 时行为与无项目模式完全一致）。
    // renderCheck 来自 --rendercheck=<scene>（M16.0 帧哈希模式；Active()=false 时行为不变）。
    explicit EditorLayer(std::string initialScenePath = {}, EditorProjectMode projectMode = {},
                         RenderCheckOptions renderCheck = {},
                         std::string initialWorldPath = {});
    ~EditorLayer() override;

    void OnAttach(EngineContext& ctx) override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;
    bool OnEvent(Event& event) override;

    [[nodiscard]] const char* GetName() const noexcept override { return "EditorLayer"; }

private:
    void SaveSettings();
    // M16.0 --rendercheck 模式的初始化：跳过 ImGui/设置加载/编辑器叠加层，只准备场景与离屏渲染。
    // M16.3 世界模式（--rendercheck-world / --worldwalk）走同一入口。
    void RenderCheckAttach(EngineContext& ctx);
    // 回读第 N 帧 → 哈希 → 可选 BMP → 关窗（场景模式与世界哈希模式共用）。
    void CompleteRenderCheckReadback();
    // M16.3 世界模式辅助：哈希模式每帧推进流送；走查模式状态机（预热 → 匀速穿越 → 汇总）。
    void UpdateWorldHash();
    void UpdateWorldWalk(float dt);

    ImGuiBackend m_ImGui;
    std::unique_ptr<EditorContext> m_Editor;
    std::string m_InitialScenePath;
    std::string m_InitialWorldPath;
    EditorProjectMode m_ProjectMode;
    std::string m_SettingsPath;
    EditorSettings m_Settings;
    bool m_Ready = false;

    // ---- M16.0 帧哈希模式（--rendercheck）----
    RenderCheckOptions m_RenderCheck;
    int m_RenderCheckFrame = 0;        // 已渲染帧数
    bool m_RenderCheckPending = false; // 第 N 帧已渲染，下一帧 OnUpdate 回读
    bool m_RenderCheckDone = false;

    // ---- M16.3 世界模式（--rendercheck-world / --worldwalk）----
    std::unique_ptr<gs::WorldHost> m_WorldHost;
    // M17.2：声明在 m_WorldHost 之后 → 析构先于宿主（与 EditorContext 口径一致）。
    std::unique_ptr<gs::TerrainSystem> m_TerrainSystem;
    // M17.2 --lod-scene=corner：渲染/流送锚点使用覆盖相机（自由相机），而非场景 Camera 实体。
    bool m_RenderCameraOverride = false;
    glm::vec3 m_RenderCameraPos{26.0f, 16.0f, 26.0f};
    glm::vec3 m_RenderCameraTarget{0.0f, 0.0f, 0.0f};
    // 非世界 rendercheck：场景含 Terrain 组件时的驻留等待状态（复用 m_WorldSettled）。
    // M16.4 编辑器世界编辑模式（world.open）：视角/重挂状态跟踪
    bool m_EditorWorldActive = false;
    // 进入世界编辑后：等场景相机实体挂载，一次性把轨道相机对齐到其位姿（超时放弃）。
    bool m_WorldCameraSyncPending = false;
    float m_WorldCameraSyncElapsed = 0.0f;
    // 哈希模式：流送收敛判定（收敛后冻结锚点、开始计帧；超时则报错关窗）
    bool m_WorldSettled = false;
    int m_WorldStableFrames = 0;
    int m_WorldWarmFrames = 0;
    // 走查状态机：0=预热（等流送收敛） 1=匀速穿越 2=结束
    int m_WalkPhase = 0;
    int m_WalkWarmFrames = 0;
    int m_WalkStableFrames = 0;
    int m_WalkFrames = 0;
    int m_WalkShots = 0;
    int m_WalkOver50 = 0;
    double m_WalkElapsed = 0.0;
    double m_WalkMaxMs = 0.0;
    double m_WalkSumMs = 0.0;
    float m_WalkNextShot = 0.0f;
    float m_WalkPendingShotTime = 0.0f;
    bool m_WalkShotPending = false;
    bool m_WalkHasLast = false;
    std::chrono::steady_clock::time_point m_WalkLastUpdate{};
    // 穿越路径（世界 XZ 边界内缩后的对角起点/终点；y 每帧按 TerrainHeight 采样）
    glm::vec3 m_WalkStartPos{0.0f, 0.0f, 0.0f};
    glm::vec3 m_WalkEndPos{0.0f, 0.0f, 0.0f};
    bool m_WalkPathReady = false;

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
    WorldPanel m_WorldPanel;                   // M16.5：世界面板（视图 → 世界）
    TerrainPanel m_TerrainPanel;               // M17.3：地形面板（视图 → 地形）
    ScriptHotReload m_ScriptHotReload;         // S4.5：脚本文件监视 + 构建 + 热重载
};

} // namespace gs::editor
