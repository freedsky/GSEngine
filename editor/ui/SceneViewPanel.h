#pragma once

#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "core/SlotMap.h"
#include "core/Types.h"
#include "framework/Entity.h"
#include "editor/core/SceneCommands.h"
#include "editor/ui/SceneGizmo.h"
#include "foundation/DebugDraw.h"
#include "foundation/DebugDraw3D.h"
#include "foundation/Lighting/CascadedShadow.h"
#include "foundation/TextRenderer.h"
#include "render/Camera2D.h"
#include "render/Camera3D.h"
#include "render/PostProcess.h"
#include "render/RenderDebug.h"
#include "render/Renderer3D.h"

namespace gs {
class Entity;
class IFramebuffer;
class IRenderer2D;
class IRenderer3D;
class Mesh;
class Scene;
} // namespace gs

namespace gs::editor {

struct EditorContext;

// ScreenSpaceCamera 相机解析上下文（指向当前场景与 3D 视图相机；3D 视图无场景相机时兜底视图相机）。
struct SceneViewUiCameraContext {
    EditorContext* editor = nullptr;
    const gs::Camera3D* viewCamera3D = nullptr;
    bool view3D = false;
};

// R2 验收修复：编辑器场景视图相机参数（「设置 → 渲染设置 → 场景视图相机」可调，
// 随 editor.settings.json 持久化；只影响轨道/兜底 3D 视图，不影响场景里的 Camera 组件）。
struct SceneCameraSettings {
    float fovDegrees = 60.0f;          // 垂直视场角（20..120°）
    float nearPlane = 0.1f;            // 近裁剪面（0.01..5 m）
    float farPlane = 100.0f;           // 远裁剪面（50..5000 m；默认 100 保持原基线）
    float orbitMaxDistance = 200.0f;   // 轨道缩放最远距离（10..2000 m）
};

// 场景视图面板（M2 离屏渲染 + 相机；M3 拾取 / 拖动 / 选中框 / 播放控制）。
//
// 每帧时序（方案书 §2.3 / §M2.5）：
//   1. EditorLayer::OnRender 最开始调用 RenderScene()（在 ImGui NewFrame 之前）：
//      按上一帧记录的面板可用区尺寸重建 FBO（带深度附件；尺寸稳定后才重建，避免拖分隔条刷日志），
//      Bind → Clear + ClearDepth → RefreshTransforms →
//      Scene::CollectDrawables(本面板收集器) → 分遍提交：
//        [2D 网格段] → [3D 段：透视兜底相机 + Depth Test，M8.3 接 Camera 组件/视图模式] →
//        [2D 段：精灵 + 选中框/空实体十字] → [UI 段：UISystem + 编辑覆盖层] → Unbind。
//   2. ImGui 帧内调用 Draw()：贴 FBO 颜色附件（uv0=(0,1)、uv1=(1,0) 翻 V）；
//      播放控制按钮；相机平移 / 滚轮锚点缩放 / F 聚焦；左键拾取（layer 升序、上层优先）
//      与拖动选中实体（世界位移经父矩阵逆变换换算成局部位置，释放时入一条 TransformCommand）。
//
// 本面板不拥有场景与纹理（归 EditorContext / ResourceManager），只借指针。
class SceneViewPanel {
public:
    SceneViewPanel();
    ~SceneViewPanel();

    SceneViewPanel(const SceneViewPanel&) = delete;
    SceneViewPanel& operator=(const SceneViewPanel&) = delete;

    // OnAttach 时调用（GL 上下文已就绪）：创建本面板独占的 2D 渲染器。
    void Init(EditorContext& ctx);
    // OnDetach 时调用（GL 上下文仍存活）：先放 FBO 再放渲染器。
    void Shutdown();

    // ImGui 帧开始之前调用：离屏渲染场景（面板尺寸 ≤0 / 无场景 / 无渲染器时跳过）。
    void RenderScene(EditorContext& ctx);
    // ImGui 帧内调用：显示场景图像、播放控制条、相机交互、拾取与拖动。
    void Draw(EditorContext& ctx);

    // 重置视角：2D 相机回到「世界原点对齐左上角、缩放 100%」，3D 轨道回到默认视角
    // （下一帧 RenderScene 生效）。
    void ResetView();

    // ---- 视图模式（M8.3）----
    // 2D：锁定现有 Camera2D 正交视角（所见与 M8.2 一致；3D 段仍用固定兜底视角）；
    // 3D：编辑态用轨道相机（Alt+LMB 环绕、RMB 平移、滚轮缩放，参数不落盘）；
    //     播放态若有 Camera 组件则按 Camera::FindActive 策略使用场景相机。
    // 切换模式只改面板视图状态，不写任何场景数据。
    enum class ViewMode { TwoD, ThreeD };
    void SetViewMode(ViewMode mode) noexcept { m_ViewMode = mode; }
    [[nodiscard]] ViewMode CurrentViewMode() const noexcept { return m_ViewMode; }
    [[nodiscard]] bool Is3DView() const noexcept { return m_ViewMode == ViewMode::ThreeD; }

    // ---- 场景视图图像坐标映射（M2 UI 事件路由 / 测试）----
    // 把窗口逻辑像素坐标映射到场景视图离屏 FBO 像素空间；上一帧没有成功画图时返回 false。
    [[nodiscard]] bool MapWindowToViewport(const glm::vec2& windowPos,
                                           glm::vec2& outViewportPx) const noexcept;
    [[nodiscard]] bool WindowPointInsideImage(const glm::vec2& windowPos) const noexcept;
    // 上一帧 ImGui 是否把图像项判为悬停（压住其他 ImGui 浮窗遮挡的情况）。
    [[nodiscard]] bool LastImageHovered() const noexcept { return m_LastImageHovered; }

    // ---- 相机状态（M4.4 持久化 / 测试）----
    [[nodiscard]] glm::vec2 CameraPosition() const noexcept { return m_Camera.Position(); }
    [[nodiscard]] float CameraZoom() const noexcept { return m_Camera.Zoom(); }
    // 恢复上次会话的相机（同时把当前场景代次记为已见，避免首帧被"切场景自动重置视角"冲掉）。
    void ApplyCameraState(glm::vec2 position, float zoom, unsigned long long loadSerial);

    // ---- 每物体光源上限 K（M15.2，控制台 light.k 命令）----
    // maxLights = 0 恢复后端默认（GL=3 / VK 探测 4..7）；非 0 钳制到 [1, 后端上限]。
    void SetLightBudgetOverride(unsigned int maxLights);
    [[nodiscard]] unsigned int MaxLightsPerObject() const;
    [[nodiscard]] unsigned int CurrentLightBudget() const;

    // ---- 阴影设置（M15.3.5，编辑器滑条 / EditorSettings 持久化）----
    void SetShadowSettings(const gs::ShadowSettings& settings) noexcept { m_ShadowSettings = settings; }
    [[nodiscard]] const gs::ShadowSettings& GetShadowSettings() const noexcept {
        return m_ShadowSettings;
    }
    void SetShadowDebugView(bool enabled) noexcept { m_ShadowDebugView = enabled; }
    [[nodiscard]] bool ShadowDebugView() const noexcept { return m_ShadowDebugView; }
    // 级联分界带可视化（3D 视图线框：远平面 + 尾部混合带），与四象限深度图开关独立。
    void SetCascadeDebugView(bool enabled) noexcept { m_CascadeDebugView = enabled; }
    [[nodiscard]] bool CascadeDebugView() const noexcept { return m_CascadeDebugView; }

    // ---- 后处理链设置（M15.5，渲染设置浮窗 / EditorSettings 持久化）----
    // enabled=false 为默认值（旧 LDR 直渲染路径逐位回归）；曝光只作为无 AmbientLight 时的兜底值，
    // 场景存在 AmbientLight 时生效曝光由 AmbientLight.exposure 覆盖（不改写这里的值）。
    void SetPostChainDesc(const gs::PostChainDesc& desc) noexcept { m_PostDesc = desc; }
    [[nodiscard]] const gs::PostChainDesc& GetPostChainDesc() const noexcept { return m_PostDesc; }

    // ---- 渲染调试视图（M15.6，渲染设置浮窗单选，EditorSettings 持久化）----
    // 六档 RenderDebugView；非法值回落 Lit。仅作用于 3D 段（UI 3D 渲染器恒 Lit）。
    void SetRenderDebugView(gs::RenderDebugView view) noexcept {
        m_RenderDebugView = gs::NormalizeRenderDebugView(view);
    }
    [[nodiscard]] gs::RenderDebugView GetRenderDebugView() const noexcept {
        return m_RenderDebugView;
    }
    // 深度调试视图归一化距离（米，默认 40；fogParams.w 写入，0 附近钳制为 40）。
    void SetDebugDepthRange(float range) noexcept {
        m_DebugDepthRange = range > 0.001f ? range : 40.0f;
    }
    [[nodiscard]] float GetDebugDepthRange() const noexcept { return m_DebugDepthRange; }

    // ---- 3D 渲染统计（M15.6：逐 pass GPU 计时 / 计数扩展，最近一个完整帧）----
    // 每次 RenderScene 的 3D 段 EndScene 后拷出（面板隐藏/无 3D 段时保留上次值）。
    [[nodiscard]] const gs::Renderer3DStats& Stats() const noexcept { return m_LastStats; }

    // ---- M16.0 帧哈希（--rendercheck）钩子 ----
    // 固定离屏目标尺寸：每帧 RenderScene 用该尺寸代替 Draw() 记录的可用区（跳过 ImGui 布局）。
    void SetForcedViewport(int width, int height) noexcept;
    // 3D 视图强制使用场景 Camera 组件（不要求播放态）；找不到相机时回落轨道相机。
    void SetForceSceneCamera(bool enabled) noexcept { m_ForceSceneCamera = enabled; }
    // 回读最近一帧离屏颜色附件（RGBA8 自顶向下行序）；无有效 FBO / 后端不支持 → false。
    [[nodiscard]] bool ReadbackFrame(std::vector<gs::u8>& outRGBA) const;

    // ---- M16.3 世界走查：自由相机覆盖（优先于场景相机与轨道相机）----
    // 世界模式下相机实体可能位于未加载 cell 或随流送卸载，走查用宿主直接给出的位姿渲染。
    void SetFreeCamera(const glm::vec3& position, const glm::vec3& target) noexcept;
    void ClearFreeCamera() noexcept;

    // ---- M16.4 世界编辑模式视角 ----
    // 进入世界编辑时把轨道相机对齐到场景相机位姿（position + forward 决定 target/yaw/pitch），
    // 之后仍由轨道/飞行输入自由操控（不锁场景相机，Alt+LMB 环绕 / RMB 环视飞行 / 中键平移 / 滚轮缩放）。
    void SetOrbitPoseFromDirection(const glm::vec3& cameraPosition, const glm::vec3& forward,
                                   float distance) noexcept;
    // 3D 视图当前实际渲染相机位置（世界编辑模式流送锚点；轨道/场景/自由相机均已反映）。
    [[nodiscard]] glm::vec3 ViewCameraPosition3D() const noexcept { return m_Camera3D.Position(); }

    // ---- R2 验收修复：场景视图相机参数（FOV/裁剪面/轨道最远距离）----
    void SetSceneCameraSettings(const SceneCameraSettings& settings);
    [[nodiscard]] const SceneCameraSettings& GetSceneCameraSettings() const noexcept {
        return m_SceneCameraSettings;
    }

private:
    bool EnsureFramebuffer(EditorContext& ctx, int width, int height);
    void DrawGrid();
    void DrawSelectionOverlay(EditorContext& ctx);
    void DrawPhysicsDebug(EditorContext& ctx);
    void DrawPhysicsDebug3D(EditorContext& ctx);
    void DrawLightDebug3D(EditorContext& ctx, bool allLights);
    void DrawMeshSelectionBox3D(EditorContext& ctx);
    void DrawUIEditOverlays(EditorContext& ctx);
    // 每帧按视图模式/播放态更新 m_Camera3D（场景相机优先（仅 3D 播放态）→ 轨道/固定兜底）。
    void UpdateCamera3D(EditorContext& ctx);
    [[nodiscard]] glm::vec3 ComputeOrbitPosition() const;

    std::unique_ptr<gs::IFramebuffer> m_Framebuffer;
    std::unique_ptr<gs::IRenderer2D> m_Renderer;
    std::unique_ptr<gs::IRenderer3D> m_Renderer3D;
    std::unique_ptr<gs::IRenderer3D> m_UiRenderer3D; // 3D 世界 UI 专用（无光照/alpha/共享深度，E6.1）
    std::shared_ptr<gs::Mesh> m_UiQuadMesh;          // 3D UI 单位四边形
    gs::Camera2D m_Camera;
    // 3D 段透视相机：2D 视图用固定兜底视角（与 M8.2 一致）；3D 视图用轨道相机
    // 或播放态的场景 Camera 组件（UpdateCamera3D 每帧写入）。
    gs::Camera3D m_Camera3D;
    ViewMode m_ViewMode = ViewMode::TwoD;
    // 3D 轨道相机参数（不落盘）：目标点 + 球坐标（yaw 绕 +Y、pitch 仰角、distance）。
    glm::vec3 m_OrbitTarget{0.0f, 0.0f, 0.0f};
    float m_OrbitDistance = 6.5f;
    float m_OrbitYaw = 0.0f;
    float m_OrbitPitch = 0.3948f; // asin(2.5 / 6.5)：与 M8.2 兜底视角 (0, 2.5, 6) 重合
    bool m_OrbitDragging = false;
    bool m_ThreeDPanning = false;
    // R2 验收修复：场景视图相机参数（默认 60°/0.1/100/200 与历史基线一致）。
    SceneCameraSettings m_SceneCameraSettings{};
    // Unity 式场景相机（M14）：右键环视 + WASD/QE 飞行（速度滚轮可调）、中键平移。
    bool m_LookDragging = false;
    float m_FlySpeed = 6.0f;
    // 变换手柄（M14，ImGuizmo 封装）：2D/3D 选中实体的移动/旋转/缩放。
    SceneGizmo m_Gizmo;
    // 本帧 3D 段相机来源（叠加文字用）：播放态命中场景 Camera 组件时为 true。
    bool m_UsingSceneCamera = false;
    std::string m_ActiveCameraName;
    glm::vec4 m_SceneCameraClearColor{0.105f, 0.115f, 0.135f, 1.0f};
    // 文本渲染器：只借字体/图集指针（由 ResourceManager 持有），随场景视图生命周期创建。
    gs::TextRenderer m_UiText;
    // 物理碰撞体线框：2D 段（DebugDraw）/ 3D 段（DebugDraw3D）各自每帧 Begin/End。
    gs::DebugDraw m_DebugDraw;
    gs::DebugDraw3D m_DebugDraw3D;

    // M15.3 阴影参数（运行时滑条可调，OnDetach 写回 editor.settings.json）与 Shadow 调试档。
    gs::ShadowSettings m_ShadowSettings;
    bool m_ShadowDebugView = false;
    bool m_CascadeDebugView = false;

    // M15.5 后处理链（运行时工具栏可调，OnDetach 写回 editor.settings.json）。
    gs::PostChainDesc m_PostDesc;

    // M15.6 渲染调试视图与最近一帧 3D 统计（渲染设置浮窗 / prof render 读）。
    gs::RenderDebugView m_RenderDebugView = gs::RenderDebugView::Lit;
    float m_DebugDepthRange = 40.0f;
    gs::Renderer3DStats m_LastStats;

    // Draw 记录面板可用区（像素取整）→ 下一帧 RenderScene 使用；≤0 表示面板不可见。
    int m_PendingWidth = 0;
    int m_PendingHeight = 0;

    // M16.0 帧哈希钩子：>0 时每帧强制用该尺寸渲染；true 时 3D 视图无条件用场景 Camera。
    int m_ForcedWidth = 0;
    int m_ForcedHeight = 0;
    bool m_ForceSceneCamera = false;
    // M16.3 世界走查自由相机（m_FreeCameraActive 时覆盖 3D 相机）。
    bool m_FreeCameraActive = false;
    glm::vec3 m_FreeCameraPos{0.0f, 0.0f, 0.0f};
    glm::vec3 m_FreeCameraTarget{0.0f, 0.0f, 1.0f};

    // P3-E3：ScreenSpaceCamera 相机解析上下文（指向 RenderScene 的 EditorContext；
    // 回调安装到 GuiRender，供渲染/拾取的 UpdateLayout 使用）。
    SceneViewUiCameraContext m_UiCameraResolveCtx{};

    int m_FramebufferWidth = 0;
    int m_FramebufferHeight = 0;

    // 上一帧图像在窗口中的屏幕矩形（ImGui 逻辑像素）：事件路由把鼠标换算到 FBO 像素。
    glm::vec2 m_ImageScreenMin{0.0f, 0.0f};
    glm::vec2 m_ImageScreenSize{0.0f, 0.0f};
    bool m_ImageRectValid = false;
    bool m_LastImageHovered = false;

    // 尺寸稳定检测：面板尺寸变化后连续两帧一致才重建 FBO（拖分隔条时不每帧重建）。
    int m_SettleWidth = 0;
    int m_SettleHeight = 0;

    // 视角尚未被用户操作（平移/缩放/聚焦）时为 true：相机始终"世界原点对齐左上角、
    // 缩放 100%"。面板尺寸变化（首帧停靠布局生效、拖分隔条、改窗口大小）时自动重新居中。
    bool m_FollowOrigin = true;
    bool m_NeedResetView = true;
    bool m_Panning = false;
    unsigned long long m_SeenLoadSerial = 0;

    // ---- M3.6 实体拖动会话（按下记 before，鼠标释放入一条 TransformCommand）----
    bool m_DraggingEntity = false;
    EntityId m_DragEntity{};
    glm::vec2 m_DragStartWorld{0.0f, 0.0f};    // 按下时的世界坐标（光标锚点）
    glm::vec2 m_DragStartWorldPos{0.0f, 0.0f}; // 按下时实体世界位置
    TransformValues m_DragBefore;

    // ---- M3 场景视图 UI 布局拖动（一次拖拽 = 一条 ComponentFieldCommand）----
    bool m_DraggingUILayout = false;
    EntityId m_DragUIEntity{};
    glm::vec2 m_DragUIStartPointerFb{0.0f, 0.0f};
    float m_DragUILayoutScale = 1.0f;
    glm::vec4 m_DragUILayoutStartOffset{0.0f, 0.0f, 0.0f, 0.0f};
    // 3D 视图（WorldSpace / SS-Camera）与 2D 视图 SS-Camera 预览：按画布指针换算求 UI 局部坐标差拖动。
    bool m_DragUILayout3D = false;
    EntityId m_DragUICanvasRoot{};
    glm::vec2 m_DragUIStartUiPoint{0.0f, 0.0f};
    nlohmann::json m_DragUILayoutBefore;
};

} // namespace gs::editor
