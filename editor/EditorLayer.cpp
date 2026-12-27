#include "editor/EditorLayer.h"

#include <charconv>
#include <cmath>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "imgui.h"
#include "ImGuizmo.h"

#include "core/Color.h"
#include "core/Event.h"
#include "core/Log.h"
#include "editor/core/EditorActions.h"
#include "editor/core/EditorCommands.h"
#include "editor/core/EditorContext.h"
#include "editor/ui/EditorLayout.h"
#include "editor/ui/EditorModals.h"
#include "editor/ui/MainMenuBar.h"
#include "editor/ui/PropertyRegistry.h"
#include "editor/ui/StatusBar.h"
#include "editor/ui/Toolbar.h"
#include "foundation/Console.h"
#include "foundation/ModelCache.h"
#include "foundation/PrimitiveMeshCache.h"
#include "foundation/ProfilerCommands.h"
#include "framework/Scene.h"
#include "framework/gui/UISystem.h"
#include "framework/physics/CharacterController2D.h"
#include "framework/physics/CharacterController3D.h"
#include "platform/Input.h"
#include "platform/Window.h"
#include "render/Device.h"
#include "render/GraphicsApi.h"

namespace gs::editor {
namespace {

// 面板之间露出的画布底色（深灰蓝，与 ImGui 深色主题协调）。
constexpr Color kEditorClearColor{0.075f, 0.082f, 0.098f, 1.0f};

void DrivePlayCharacterInput(EditorContext& ctx, float dt) {
    if (ctx.scene == nullptr) {
        return;
    }
    const IInput& input = ctx.engine.input;
    float horizontal = 0.0f;
    if (input.IsKeyDown(Key::A) || input.IsKeyDown(Key::Left)) {
        horizontal -= 1.0f;
    }
    if (input.IsKeyDown(Key::D) || input.IsKeyDown(Key::Right)) {
        horizontal += 1.0f;
    }
    const bool jumpPressed = input.WasKeyPressed(Key::Space) ||
                             input.WasKeyPressed(Key::W) ||
                             input.WasKeyPressed(Key::Up);

    // 3D 角色：W/Up = -Z（朝屏幕内），S/Down = +Z，A/Left = -X，D/Right = +X；空格跳跃。
    glm::vec3 move3D{0.0f, 0.0f, 0.0f};
    if (input.IsKeyDown(Key::W) || input.IsKeyDown(Key::Up)) {
        move3D.z -= 1.0f;
    }
    if (input.IsKeyDown(Key::S) || input.IsKeyDown(Key::Down)) {
        move3D.z += 1.0f;
    }
    if (input.IsKeyDown(Key::A) || input.IsKeyDown(Key::Left)) {
        move3D.x -= 1.0f;
    }
    if (input.IsKeyDown(Key::D) || input.IsKeyDown(Key::Right)) {
        move3D.x += 1.0f;
    }
    const float move3DLength = glm::length(move3D);
    if (move3DLength > 1.0e-5f) {
        move3D /= move3DLength;
    }
    const bool jump3DPressed = input.WasKeyPressed(Key::Space);
    const float stepDt = std::isfinite(dt) && dt > 0.0f ? dt : 0.0f;

    ctx.scene->ForEachEntity([horizontal, jumpPressed, move3D, move3DLength, jump3DPressed,
                              stepDt](Entity& entity) {
        if (!entity.active) {
            return;
        }
        if (CharacterController2D* controller = entity.Get<CharacterController2D>();
            controller != nullptr) {
            controller->SetMoveInput(horizontal);
            if (jumpPressed) {
                controller->Jump();
            }
        }
        if (CharacterController3D* controller = entity.Get<CharacterController3D>();
            controller != nullptr) {
            if (move3DLength > 1.0e-5f && stepDt > 0.0f) {
                controller->Move(move3D * controller->moveSpeed * stepDt);
            }
            if (jump3DPressed) {
                controller->Jump();
            }
        }
    });
}

void DrainScenePhysicsEvents(EditorContext& ctx) {
    if (ctx.scene == nullptr) {
        return;
    }
    std::vector<std::unique_ptr<Event>> events = ctx.scene->DrainPhysicsEvents();
    for (const std::unique_ptr<Event>& event : events) {
        if (event == nullptr) {
            continue;
        }
        const EventType type = event->GetType();
        if (type == EventType::CollisionEnter2D) {
            const auto& collision = static_cast<const CollisionEnter2DEvent&>(*event);
            const Entity* a = ctx.scene->Find(collision.A());
            const Entity* b = ctx.scene->Find(collision.B());
            GS_LOG_INFO("物理事件: CollisionEnter2D '{}' <-> '{}' point=({:.1f}, {:.1f}) "
                        "normal=({:.2f}, {:.2f}) impulse={:.2f} depth={:.2f} trigger={}",
                        a != nullptr ? a->name : "<?>", b != nullptr ? b->name : "<?>",
                        collision.Point().x, collision.Point().y, collision.Normal().x,
                        collision.Normal().y, collision.Impulse(), collision.Depth(),
                        collision.IsTrigger() ? "true" : "false");
        } else if (type == EventType::CollisionExit2D) {
            const auto& collision = static_cast<const CollisionExit2DEvent&>(*event);
            const Entity* a = ctx.scene->Find(collision.A());
            const Entity* b = ctx.scene->Find(collision.B());
            GS_LOG_INFO("物理事件: CollisionExit2D '{}' <-> '{}' trigger={}",
                        a != nullptr ? a->name : "<?>", b != nullptr ? b->name : "<?>",
                        collision.IsTrigger() ? "true" : "false");
        } else if (type == EventType::CollisionEnter3D) {
            const auto& collision = static_cast<const CollisionEnter3DEvent&>(*event);
            const Entity* a = ctx.scene->Find(collision.A());
            const Entity* b = ctx.scene->Find(collision.B());
            GS_LOG_INFO("物理事件: CollisionEnter3D '{}' <-> '{}' point=({:.2f}, {:.2f}, {:.2f}) "
                        "normal=({:.2f}, {:.2f}, {:.2f}) impulse={:.2f} trigger={}",
                        a != nullptr ? a->name : "<?>", b != nullptr ? b->name : "<?>",
                        collision.Point().x, collision.Point().y, collision.Point().z,
                        collision.Normal().x, collision.Normal().y, collision.Normal().z,
                        collision.Impulse(), collision.IsTrigger() ? "true" : "false");
        } else if (type == EventType::CollisionExit3D) {
            const auto& collision = static_cast<const CollisionExit3DEvent&>(*event);
            const Entity* a = ctx.scene->Find(collision.A());
            const Entity* b = ctx.scene->Find(collision.B());
            GS_LOG_INFO("物理事件: CollisionExit3D '{}' <-> '{}' trigger={}",
                        a != nullptr ? a->name : "<?>", b != nullptr ? b->name : "<?>",
                        collision.IsTrigger() ? "true" : "false");
        }
    }
}

} // namespace

EditorLayer::EditorLayer(std::string initialScenePath, EditorProjectMode projectMode)
    : m_InitialScenePath(std::move(initialScenePath)),
      m_ProjectMode(std::move(projectMode)) {}

EditorLayer::~EditorLayer() = default;

void EditorLayer::OnAttach(EngineContext& ctx) {
    Layer::OnAttach(ctx);

    // ① ImGui 后端（GL 上下文此时已由 Application 建好；失败则本层保持非就绪）
    //    M4 项目模式：imgui.ini 落 <项目>/.editor（stateDir 为空 = 旧行为 exe 同目录）。
    const std::string stateDir = m_ProjectMode.active ? m_ProjectMode.stateDir : std::string{};
    if (!m_ImGui.Init(ctx, stateDir)) {
        GS_LOG_ERROR("编辑器: ImGui 后端初始化失败，编辑器界面不可用");
        return;
    }

    // ② 服务集合（必须晚于 ImGui 初始化：字体失败时已有日志可用）
    m_Editor = std::make_unique<EditorContext>(ctx);

    // ③ 控制台命令：引擎内置 help/clear 已有；prof 复用（M15.6 注入 prof render 报告回调）；
    //    编辑器命令（edit.open 等）
    RegisterProfilerCommands(m_Editor->console, [this](Console& out) {
        const gs::Renderer3DStats& stats = m_SceneViewPanel.Stats();
        out.Print(std::format("3D 渲染统计（最近一帧）| 调试视图 {}（{}）| GPU 计时 {}",
                              gs::RenderDebugViewName(stats.debugView),
                              static_cast<int>(stats.debugView),
                              stats.gpuTimingActive ? "有效" : "不可用/预热中"));
        if (stats.gpuTimingActive) {
            out.Print(std::format(
                "  GPU 逐 pass: 阴影 {:.2f}ms | 场景 {:.2f}ms | 后处理 {:.2f}ms | 合计 {:.2f}ms",
                stats.gpuShadowMs, stats.gpuSceneMs, stats.gpuPostMs, stats.gpuTotalMs));
        } else {
            out.Print("  GPU 逐 pass: 尚未测得（后端不支持时间戳或首帧预热）");
        }
        out.Print(std::format("  绘制: draw={} 三角={} | 合批前提交={} 实例化={} 批/{} 实例 "
                              "省={} 选光拆分={} | 遮罩={} 半透明={}",
                              stats.drawCalls, stats.triangleCount, stats.submittedDraws,
                              stats.instancedDraws, stats.instancesDrawn, stats.savedDraws,
                              stats.lightSplitBatches, stats.alphaTestDraws,
                              stats.translucentDraws));
        out.Print(std::format("  阴影: draw={} 三角={} | 后处理: {} MSAA {}x pass={} | "
                              "管线缓存={}（逐出 {}）| UBO 上传={} B",
                              stats.shadowDrawCalls, stats.shadowTriangles,
                              stats.postChainActive ? "开" : "关", stats.postMsaaSamples,
                              stats.postPasses, stats.pipelineCacheEntries,
                              stats.pipelineCacheEvictions, stats.uboUploadBytes));
    });
    RegisterEditorCommands(*m_Editor);

    // ④ 日志接收器：main 已在创建 Application 前安装（捕获启动日志），这里幂等补齐
    ConsolePanel::InstallLogCapture();

    // ⑤ 属性绘制器（内置 4 组件；插件组件在此之后再追加自己的 RegisterDrawer）
    PropertyRegistry::RegisterBuiltinDrawers();

    // ⑥ 初始场景（M4.4；M4 项目模式沿用同一套规则，仅路径解析根与状态目录换成项目内）：
    //    --open 优先；否则上次会话的 lastScene（若还能打开）；否则 assets/scenes 下第一个
    //    .scene；都没有 → 空场景（OpenInitial 的既有兜底）。
    m_SettingsPath = (stateDir.empty() ? ImGuiBackend::ExeDirectory() : stateDir) +
                     "/editor.settings.json";
    m_Settings = EditorSettings::Load(m_SettingsPath);
    m_Editor->showHierarchy = m_Settings.showHierarchy;
    m_Editor->showInspector = m_Settings.showInspector;
    m_Editor->showSceneView = m_Settings.showSceneView;
    m_Editor->showProject = m_Settings.showProject;
    m_Editor->showConsole = m_Settings.showConsole;
    m_Editor->showRenderSettings = m_Settings.showRenderSettings;

    bool openedInitial = false;
    if (!m_InitialScenePath.empty()) {
        openedInitial = m_Editor->files.OpenInitial(m_InitialScenePath, &ctx.resources);
    } else if (!m_Settings.lastScene.empty()) {
        openedInitial = m_Editor->files.Open(m_Settings.lastScene, &ctx.resources);
        if (!openedInitial) {
            GS_LOG_WARN("编辑器: 上次打开的场景 '{}' 已无法打开，回退到默认场景", m_Settings.lastScene);
        }
    }
    if (!openedInitial) {
        (void)m_Editor->files.OpenInitial({}, &ctx.resources);
    }
    // 启动时撤销栈为空且与存档点一致（Revision 0 == SavedRevision 0）→ 干净的未修改态。

    // ⑦ 场景视图渲染器（需要 GL 上下文；OnAttach 时已就绪）+ 恢复上次相机（M4.4）
    m_SceneViewPanel.Init(*m_Editor);
    // M15.3：恢复上次会话的阴影参数（滑条面板可调，OnDetach 写回）。
    {
        gs::ShadowSettings shadowSettings;
        shadowSettings.maxDistance = m_Settings.shadowMaxDistance;
        shadowSettings.splitLambda = m_Settings.shadowSplitLambda;
        shadowSettings.blendFraction = m_Settings.shadowBlendFraction;
        shadowSettings.depthBias = m_Settings.shadowDepthBias;
        shadowSettings.slopeBias = m_Settings.shadowSlopeBias;
        shadowSettings.normalBias = m_Settings.shadowNormalBias;
        m_SceneViewPanel.SetShadowSettings(shadowSettings);
        m_SceneViewPanel.SetShadowDebugView(m_Settings.shadowDebugView);
        m_SceneViewPanel.SetCascadeDebugView(m_Settings.shadowCascadeView);
    }
    // M15.5：恢复上次会话的后处理链设置（工具栏可调，OnDetach 写回）。
    {
        gs::PostChainDesc postDesc;
        postDesc.enabled = m_Settings.postEnabled;
        postDesc.msaaSamples = m_Settings.postMsaa;
        postDesc.bloom.enabled = m_Settings.postBloomEnabled;
        postDesc.bloom.threshold = m_Settings.postBloomThreshold;
        postDesc.bloom.softKnee = m_Settings.postBloomSoftKnee;
        postDesc.bloom.intensity = m_Settings.postBloomIntensity;
        postDesc.tonemap.enabled = m_Settings.postTonemapEnabled;
        postDesc.tonemap.exposure = m_Settings.postExposure;
        postDesc.grading.enabled = m_Settings.postGradingEnabled;
        postDesc.grading.lift = glm::vec3{m_Settings.postLift[0], m_Settings.postLift[1],
                                          m_Settings.postLift[2]};
        postDesc.grading.gamma = glm::vec3{m_Settings.postGamma[0], m_Settings.postGamma[1],
                                           m_Settings.postGamma[2]};
        postDesc.grading.gain = glm::vec3{m_Settings.postGain[0], m_Settings.postGain[1],
                                          m_Settings.postGain[2]};
        postDesc.grading.vignetteIntensity = m_Settings.postVignetteIntensity;
        postDesc.grading.vignetteSoftness = m_Settings.postVignetteSoftness;
        postDesc.fxaa.enabled = m_Settings.postFxaaEnabled;
        postDesc.fxaa.edgeThreshold = m_Settings.postFxaaEdgeThreshold;
        m_SceneViewPanel.SetPostChainDesc(postDesc);
    }
    // M15.6：恢复上次会话的渲染调试视图档位（越界回落 Lit；渲染设置浮窗可切换）。
    m_SceneViewPanel.SetRenderDebugView(
        gs::RenderDebugViewFromInt(m_Settings.renderDebugView));
    // M15.2：每物体本地光上限 K 的运行时覆盖（验收「K 值切换光数变化可观察」用）。
    m_Editor->console.Register(
        "light.k",
        "light.k [auto|1..7]   查看/设置每物体本地光上限 K（默认按后端探测：GL=3 / VK=4..7）",
        [this](Console& out, const std::vector<std::string>& args) {
            const unsigned int backendMax = m_SceneViewPanel.MaxLightsPerObject();
            if (args.empty()) {
                out.Print(std::format(
                    "每物体本地光上限 K={}（后端探测上限 {}；可用 light.k auto 或 light.k 1..{} 覆盖）",
                    m_SceneViewPanel.CurrentLightBudget(), backendMax,
                    backendMax > 0 ? backendMax : 7u));
                return;
            }
            if (args[0] == "auto" || args[0] == "0") {
                m_SceneViewPanel.SetLightBudgetOverride(0);
                out.Print(std::format("每物体本地光上限已恢复后端默认 K={}",
                                      m_SceneViewPanel.CurrentLightBudget()));
                return;
            }
            int value = 0;
            const char* begin = args[0].data();
            const char* end = begin + args[0].size();
            const auto parsed = std::from_chars(begin, end, value);
            if (parsed.ec != std::errc{} || parsed.ptr != end || value < 1) {
                out.Print("用法: light.k [auto|1..7]");
                return;
            }
            m_SceneViewPanel.SetLightBudgetOverride(static_cast<unsigned int>(value));
            out.Print(std::format("每物体本地光上限 K={}（后端上限 {}；light.k auto 恢复默认）",
                                  m_SceneViewPanel.CurrentLightBudget(), backendMax));
        });
    if (m_Settings.hasCamera) {
        m_SceneViewPanel.ApplyCameraState({m_Settings.cameraX, m_Settings.cameraY},
                                          m_Settings.cameraZoom, m_Editor->files.LoadSerial());
    }

    // ⑧ 原始事件旁路：SDL 原始事件先送给 ImGui，再转成引擎 Event 分发
    ctx.window.SetRawEventListener(&ImGuiBackend::OnRawEvent, nullptr);

    m_Ready = true;
    GS_LOG_INFO("编辑器就绪 | 后端 {} | 窗口 {}x{} | 设置 {} | 项目 {}",
                ToString(ctx.api), ctx.windowSize.width, ctx.windowSize.height,
                m_SettingsPath,
                m_ProjectMode.active ? (m_ProjectMode.projectDir + "（状态目录 " +
                                        (m_ProjectMode.stateDir.empty()
                                             ? std::string{"exe 同目录"}
                                             : m_ProjectMode.stateDir) +
                                        "）")
                                     : std::string{"(无，传统模式)"});
}

void EditorLayer::OnDetach() {
    // 逆序清理（方案书 §2.3）：
    //   存设置 → 摘事件钩子 + 恢复输入 → 注销日志接收器 → 释放 FBO/渲染器 → 关 ImGui（GL 上下文仍活）
    //   → 释放服务集合。
    SaveSettings();
    if (m_Editor != nullptr) {
        TeardownPlayPhysics(*m_Editor);
    }
    if (m_Ctx != nullptr) {
        m_Ctx->window.SetRawEventListener(nullptr, nullptr);
        if (m_InputDisabled) {
            m_Ctx->input.SetEnabled(true); // 退出时必须把轮询屏蔽恢复（M4.1）
            m_InputDisabled = false;
        }
    }
    ConsolePanel::ShutdownLogCapture();
    m_SceneViewPanel.Shutdown();
    m_ImGui.Shutdown();
    m_Editor.reset();
    // 进程级图元网格缓存持有 GPU Mesh：场景与渲染器已释放、GL 上下文仍存活时显式清空，
    // 避免静态析构晚于图形后端销毁。模型网格同理先清。
    ModelCache::Clear();
    PrimitiveMeshCache::Clear();
    m_Ready = false;
    Layer::OnDetach();
}

void EditorLayer::SaveSettings() {
    if (m_Editor == nullptr || m_SettingsPath.empty()) {
        return;
    }
    EditorSettings settings = m_Settings;
    if (m_Editor->files.HasPath()) {
        settings.lastScene = m_Editor->files.Path();
    }
    // 相机：总是写入当前值（含默认视角），下次启动即可原样恢复。
    settings.hasCamera = true;
    const glm::vec2 cameraPos = m_SceneViewPanel.CameraPosition();
    settings.cameraX = cameraPos.x;
    settings.cameraY = cameraPos.y;
    settings.cameraZoom = m_SceneViewPanel.CameraZoom();
    settings.showHierarchy = m_Editor->showHierarchy;
    settings.showInspector = m_Editor->showInspector;
    settings.showSceneView = m_Editor->showSceneView;
    settings.showProject = m_Editor->showProject;
    settings.showConsole = m_Editor->showConsole;
    settings.showRenderSettings = m_Editor->showRenderSettings;
    const gs::ShadowSettings& shadow = m_SceneViewPanel.GetShadowSettings();
    settings.shadowMaxDistance = shadow.maxDistance;
    settings.shadowSplitLambda = shadow.splitLambda;
    settings.shadowBlendFraction = shadow.blendFraction;
    settings.shadowDepthBias = shadow.depthBias;
    settings.shadowSlopeBias = shadow.slopeBias;
    settings.shadowNormalBias = shadow.normalBias;
    settings.shadowDebugView = m_SceneViewPanel.ShadowDebugView();
    settings.shadowCascadeView = m_SceneViewPanel.CascadeDebugView();
    const gs::PostChainDesc& post = m_SceneViewPanel.GetPostChainDesc();
    settings.postEnabled = post.enabled;
    settings.postMsaa = gs::NormalizeMsaaSamples(post.msaaSamples);
    settings.postBloomEnabled = post.bloom.enabled;
    settings.postBloomThreshold = post.bloom.threshold;
    settings.postBloomSoftKnee = post.bloom.softKnee;
    settings.postBloomIntensity = post.bloom.intensity;
    settings.postTonemapEnabled = post.tonemap.enabled;
    settings.postExposure = post.tonemap.exposure;
    settings.postGradingEnabled = post.grading.enabled;
    for (int i = 0; i < 3; ++i) {
        settings.postLift[i] = post.grading.lift[i];
        settings.postGamma[i] = post.grading.gamma[i];
        settings.postGain[i] = post.grading.gain[i];
    }
    settings.postVignetteIntensity = post.grading.vignetteIntensity;
    settings.postVignetteSoftness = post.grading.vignetteSoftness;
    settings.postFxaaEnabled = post.fxaa.enabled;
    settings.postFxaaEdgeThreshold = post.fxaa.edgeThreshold;
    settings.renderDebugView =
        static_cast<int>(m_SceneViewPanel.GetRenderDebugView());
    m_Settings = settings;
    (void)settings.Save(m_SettingsPath);
}

void EditorLayer::OnUpdate(float dt) {
    // 轮询路径屏蔽（M4.1）：不变量 —— 文本框激活时 input.SetEnabled(false)，
    // 退出文本输入立即恢复，序列/控制台等下层轮询 IsKeyDown 的玩法逻辑不会被打字驱动。
    if (m_Ctx != nullptr) {
        const bool wantDisabled = m_WantTextInput;
        if (wantDisabled != m_InputDisabled) {
            m_Ctx->input.SetEnabled(!wantDisabled);
            m_InputDisabled = wantDisabled;
            GS_LOG_INFO("编辑器: 输入门控 → input.SetEnabled({})",
                        wantDisabled ? "false（文本输入中）" : "true（退出文本输入）");
        }
    }

    if (m_Editor == nullptr || m_Editor->scene == nullptr) {
        return;
    }
    EditorContext& ctx = *m_Editor;

    // 播放中：这是编辑态唯一会调 Scene::Update 的地方（Animator 等组件按 dt 推进）。
    // 暂停/编辑态：只刷新世界矩阵（脏才重算），不驱动组件逻辑。
    if (ctx.play.IsPlaying()) {
        DrivePlayCharacterInput(ctx, dt);
        ctx.scene->Update(dt);
    } else {
        ctx.scene->RefreshTransforms();
    }
    // 物理事件队列：播放/暂停/单步都会在 Scene::Update 或 Step 中入队，这里统一取走并记录
    // （M9.1 宿主示例路径；后续玩法层可在此把事件转发给 Layer::OnEvent）。
    DrainScenePhysicsEvents(ctx);

    // 选中校验：实体被销毁 / 场景结构命令重载 / 停止播放后，世代句柄自然失配 → 剔除。
    ctx.selection.Prune(*ctx.scene);
}

void EditorLayer::OnRender() {
    if (!m_Ready || m_Editor == nullptr) {
        return;
    }

    // ① 先把场景渲进场景视图的离屏 FBO（在 ImGui NewFrame 之前）。
    //    内部会 Bind/Unbind 并把视口还给窗口；无场景 / 面板尺寸为 0 时自动跳过。
    m_SceneViewPanel.RenderScene(*m_Editor);

    // ② 清窗口默认帧缓冲（编辑器底色）；随后 ImGui 叠上去。
    m_Ctx->device.SetViewport(m_Ctx->windowSize);
    m_Ctx->device.SetClearColor(kEditorClearColor);
    m_Ctx->device.Clear();

    if (!m_ImGui.BeginFrame()) {
        return;
    }
    // ImGuizmo 每帧初始化（内部起一个 NoInputs 隐藏窗口并清空手柄状态）：约定在
    // ImGui::NewFrame() 之后立刻调用；场景视图的 Manipulate 再覆盖成自己的 DrawList。
    ImGuizmo::BeginFrame();

    // 顺序有讲究：Viewport Side Bar 先提交（它们决定本帧工作区）：
    // 顶部主菜单栏 → 工具栏 → 底部状态栏；DockSpace 再占据剩余区域，最后各面板以普通窗口 Begin 进停靠节点。
    MainMenuBar::Draw(*m_Editor);
    Toolbar::Draw(*m_Editor);
    StatusBar::Draw(*m_Editor);
    EditorLayout::DrawDockSpace(ImGui::GetMainViewport());

    m_HierarchyPanel.Draw(*m_Editor);
    m_InspectorPanel.Draw(*m_Editor);
    m_SceneViewPanel.Draw(*m_Editor);
    m_ProjectPanel.Draw(*m_Editor);
    m_ConsolePanel.Draw(*m_Editor);
    m_RenderSettingsPanel.Draw(*m_Editor, m_SceneViewPanel);

    // 模态框放在所有面板之后：根 ID 栈打开/渲染同一个弹出层（未保存新建确认、另存为、打开场景）。
    EditorModals::Draw(*m_Editor);

    // 缓存本帧 ImGui 捕获状态（M4.1）：OnEvent / OnUpdate 在下一帧开头读它。
    const ImGuiIO& io = ImGui::GetIO();
    m_WantCaptureMouse = io.WantCaptureMouse;
    m_WantCaptureKeyboard = io.WantCaptureKeyboard;
    m_WantTextInput = io.WantTextInput;
    m_ImGuiPopupOpen =
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);

    m_ImGui.EndFrame();
}

bool EditorLayer::OnEvent(Event& event) {
    if (!m_Ready || m_Editor == nullptr) {
        return false;
    }
    const EventType type = event.GetType();

    // ---- 修饰键自跟踪（所有提前返回之前）----
    // 标题栏失焦时按着的修饰键收不到抬起事件，必须在 WindowFocus 里清掉，否则回来后
    // 字母键会一直被当成 Ctrl+字母（与 ConsoleLayer 同款处理）。
    if (type == EventType::KeyPressed || type == EventType::KeyReleased) {
        const Key key = (type == EventType::KeyPressed)
                            ? static_cast<const KeyPressedEvent&>(event).GetKey()
                            : static_cast<const KeyReleasedEvent&>(event).GetKey();
        const bool pressed = (type == EventType::KeyPressed);
        if (key == Key::LeftControl || key == Key::RightControl) {
            m_CtrlHeld = pressed;
        } else if (key == Key::LeftShift || key == Key::RightShift) {
            m_ShiftHeld = pressed;
        }
    }

    // ---- 窗口级事件永远放行：关闭 / 改尺寸 / 焦点 ----
    switch (type) {
        case EventType::WindowClose:
        case EventType::WindowResize:
            return false;
        case EventType::WindowFocus:
            m_CtrlHeld = false;
            m_ShiftHeld = false;
            if (m_Editor->play.IsRunning()) {
                gs::gui::UISystem::Reset(); // 失焦可能收不到抬起事件，清掉悬挂 press/capture
            }
            return false;
        default:
            break;
    }

    // 记录最新窗口鼠标坐标；按钮/滚轮事件不带坐标，沿用最后一次移动位置。
    if (type == EventType::MouseMoved) {
        const auto& moveEvent = static_cast<const MouseMovedEvent&>(event);
        m_LastMouseWindowPos = glm::vec2{moveEvent.X(), moveEvent.Y()};
        m_HasMouseWindowPos = true;
    } else if (!m_HasMouseWindowPos && m_Ctx != nullptr) {
        m_LastMouseWindowPos = m_Ctx->input.MousePosition();
    }

    // ---- 全局快捷键（M4.2，动作表）：必须未被 ImGui 捕获、且没有模态框 ----
    // 在 InputText 里按 Ctrl+S 时 WantCaptureKeyboard/WantTextInput 为真 → 不触发保存。
    if (type == EventType::KeyPressed) {
        const auto& keyEvent = static_cast<const KeyPressedEvent&>(event);
        if (!keyEvent.IsRepeat() && !m_WantCaptureKeyboard && !m_WantTextInput &&
            !m_Editor->anyModalOpen) {
            if (HandleEditorShortcut(*m_Editor, keyEvent.GetKey(), m_CtrlHeld, m_ShiftHeld)) {
                return true; // 命中的快捷键事件归编辑器，不再传给下层
            }
        }
    }

    // ---- 其余输入事件：ImGui 已捕获时吞掉，避免驱动下方玩法层（M4.1 事件路径）----
    const bool capturedByUi = m_WantCaptureMouse || m_WantCaptureKeyboard;
    switch (type) {
        case EventType::KeyPressed:
        case EventType::KeyReleased:
            return capturedByUi;
        case EventType::TextInput:
            return capturedByUi;
        case EventType::MouseMoved:
        case EventType::MouseButtonPressed:
        case EventType::MouseButtonReleased:
        case EventType::MouseScrolled:
            break;
        default:
            return false;
    }

    // ---- M2 播放态 UI 输入路由：ImGui 模态/弹窗优先 → UISystem 捕获/悬停 → 世界层 ----
    // M8.4 §8.4.2 收口确认：这是编辑态拾取（ScenePicking.h::PickEntityAt：UI → 3D/2D）在播放态的
    // 对应链——UI 优先且 HandleEvent 返回 true 时直接截断（return true），世界/玩法层不可见；
    // 编辑态拾取只在非播放态执行，两条路径互斥，不存在同一事件被 UI 与世界各消费一次。
    // 注意：UI 实体同时挂 SpriteRenderer/MeshRenderer 的误配置在 CollectDrawables 已按 UI 域排除。
    if (m_Editor->play.IsPlaying() && !m_Editor->anyModalOpen && !m_ImGuiPopupOpen) {
        glm::vec2 viewportPx{0.0f, 0.0f};
        const bool mapped =
            m_SceneViewPanel.MapWindowToViewport(m_LastMouseWindowPos, viewportPx);
        const bool captured = gs::gui::UISystem::HasPointerCapture();
        const bool insideImage =
            m_SceneViewPanel.WindowPointInsideImage(m_LastMouseWindowPos);
        const bool imageHovered = m_SceneViewPanel.LastImageHovered();
        if (mapped && m_Editor->scene != nullptr && (captured || imageHovered)) {
            if (gs::gui::UISystem::HandleEvent(*m_Editor->scene, event, &viewportPx)) {
                return true; // UI 消费（悬停/点击/拖动/滚动归 UI，世界层不可见）
            }
            if (insideImage && imageHovered) {
                return false; // 指针在场景视图内且未被 UI 消费 → 放行给下方玩法层
            }
        }
    }
    return capturedByUi;
}

} // namespace gs::editor
