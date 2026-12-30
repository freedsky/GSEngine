#include "editor/EditorLayer.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "imgui.h"
#include "ImGuizmo.h"

#include "assets/AssetPaths.h"
#include "core/Color.h"
#include "core/Event.h"
#include "core/Log.h"
#include "editor/core/EditorActions.h"
#include "editor/core/EditorCommands.h"
#include "editor/core/EditorContext.h"
#include "editor/core/TerrainSceneTools.h"
#include "editor/core/WorldFileService.h"
#include "editor/core/WorldGen.h"
#include "editor/core/WorldReport.h"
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
#include "foundation/TerrainFixture.h"
#include "foundation/World/StreamScheduler.h"
#include "framework/Camera.h"
#include "framework/Scene.h"
#include "framework/Terrain/Terrain.h"
#include "framework/Terrain/TerrainDataAsset.h"
#include "framework/Terrain/TerrainSystem.h"
#include "framework/World/WorldHost.h"
#include "foundation/World/WorldIndex.h"
#include "framework/gui/UISystem.h"
#include "framework/physics/CharacterController2D.h"
#include "framework/physics/CharacterController3D.h"
#include "platform/FileSystem.h"
#include "scripting/ScriptSystem.h"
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

// M16.3 世界模式路径：绝对路径原样，相对路径解析到 assets/ 下。
std::string ResolveRenderCheckWorldPath(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    const bool absolute = (path.size() >= 2 && path[1] == ':') || path.front() == '/' ||
                          path.front() == '\\';
    if (absolute) {
        return path;
    }
    const std::string resolved = gs::AssetPaths::PathOf(path);
    return resolved.empty() ? path : resolved;
}

// 流送是否静止：无在途 IO / 待挂载 / 挂载中 / 卸载中，且至少有一个已挂载 cell。
bool StreamSettled(const gs::StreamStats& stats) {
    return stats.stateCounts[static_cast<int>(gs::CellState::IoInFlight)] == 0 &&
           stats.stateCounts[static_cast<int>(gs::CellState::Decoded)] == 0 &&
           stats.stateCounts[static_cast<int>(gs::CellState::Mounting)] == 0 &&
           stats.stateCounts[static_cast<int>(gs::CellState::Unloading)] == 0 && stats.submitQueue == 0 &&
           stats.mountQueue == 0 && stats.unmountQueue == 0 && stats.pendingIoResults == 0 &&
           stats.stateCounts[static_cast<int>(gs::CellState::Mounted)] > 0;
}

// 世界模式锚点：场景活动相机的世界位置（相机所在 cell 尚未挂载时退回原点）。
glm::vec3 ActiveCameraAnchor(gs::Scene& scene) {
    if (gs::Entity* cameraEntity = gs::Camera::FindActive(scene); cameraEntity != nullptr) {
        return cameraEntity->transform.WorldPosition3D();
    }
    return glm::vec3{0.0f, 0.0f, 0.0f};
}

} // namespace

EditorLayer::EditorLayer(std::string initialScenePath, EditorProjectMode projectMode,
                         RenderCheckOptions renderCheck, std::string initialWorldPath)
    : m_InitialScenePath(std::move(initialScenePath)),
      m_InitialWorldPath(std::move(initialWorldPath)),
      m_ProjectMode(std::move(projectMode)),
      m_RenderCheck(std::move(renderCheck)) {}

EditorLayer::~EditorLayer() = default;

void EditorLayer::OnAttach(EngineContext& ctx) {
    Layer::OnAttach(ctx);

    // M16.0：帧哈希模式走独立轻量初始化（不建 ImGui、不读设置、不挂事件钩子）。
    if (m_RenderCheck.Active()) {
        RenderCheckAttach(ctx);
        return;
    }

    // ① ImGui 后端（GL 上下文此时已由 Application 建好；失败则本层保持非就绪）
    //    M4 项目模式：imgui.ini 落 <项目>/.editor（stateDir 为空 = 旧行为 exe 同目录）。
    const std::string stateDir = m_ProjectMode.active ? m_ProjectMode.stateDir : std::string{};
    if (!m_ImGui.Init(ctx, stateDir)) {
        GS_LOG_ERROR("编辑器: ImGui 后端初始化失败，编辑器界面不可用");
        return;
    }

    // ② 服务集合（必须晚于 ImGui 初始化：字体失败时已有日志可用）
    m_Editor = std::make_unique<EditorContext>(ctx);
    // S3：脚本输入查询上下文（gs_input_* 经 ScriptSystem 读当前输入模块）。
    gs::ScriptSystem::Instance().SetInput(&ctx.input);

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
    }, [this](Console& out) {
        // M16.5 prof world：报告主体在 core/WorldReport（与自测共用同一份格式化实现）。
        if (m_Editor == nullptr || m_Editor->worldHost == nullptr) {
            out.Print("世界流送: 当前不在世界模式（用 world.open <世界名|路径> 或 --world= 进入）");
            return;
        }
        for (const std::string& line :
             FormatWorldStreamReport(*m_Editor->worldHost, m_Editor->terrainSystem.get())) {
            out.Print(line);
        }
    });
    RegisterEditorCommands(*m_Editor);
    // M16.3 世界生成工具（控制台命令；无头等价入口 --gen-world）
    m_Editor->console.Register(
        "world.gen",
        "world.gen [输出目录]   生成演示世界 world_demo（默认 assets/worlds/world_demo；"
        "源 scenes/demo_lighting.scene）",
        [this](Console& out, const std::vector<std::string>& args) {
            std::string dir = args.empty() ? std::string{"worlds/world_demo"} : args[0];
            const bool absolute = (dir.size() >= 2 && dir[1] == ':') || dir.front() == '/' ||
                                  dir.front() == '\\';
            const std::string resolved = absolute ? dir : gs::AssetPaths::PathOf(dir);
            if (resolved.empty()) {
                out.Print("world.gen 失败: 无法解析输出目录（assets 根不可用，请用绝对路径）");
                return;
            }
            gs::editor::WorldGenStats stats;
            std::string error;
            if (!GenerateWorldDemo("scenes/demo_lighting.scene", resolved, &stats, &error)) {
                out.Print(std::format("world.gen 失败: {}",
                                      error.empty() ? std::string{"未知错误"} : error));
                return;
            }
            m_Editor->projectRefreshSerial++;
            out.Print(std::format(
                "world.gen 完成: {} | {} cell（地形 {} / 实体 {}），写入实体 {} 个，包体 {} 字节",
                resolved, stats.cells, stats.terrainCells, stats.entityCells, stats.entities,
                stats.packageBytes));
        });

    // M16.4 场景打包为世界 / 世界编辑模式（控制台命令；无头等价入口 --pack-world）
    m_Editor->console.Register(
        "world.pack",
        "world.pack [输出目录] [世界名]   把当前场景打包为世界（默认 assets/worlds/<世界名>，"
        "世界名取当前场景名）",
        [this](Console& out, const std::vector<std::string>& args) {
            if (m_Editor->worldHost != nullptr) {
                out.Print("world.pack 失败: 当前处于世界模式，请先 world.save 或 world.close");
                return;
            }
            std::string name = args.size() >= 2 ? args[1] : std::string{};
            if (name.empty()) {
                name = m_Editor->files.HasPath()
                           ? gs::editor::DefaultWorldNameFromScene(m_Editor->files.Path())
                           : std::string{"world"};
            }
            std::string dir = args.empty() ? std::string{} : args[0];
            if (dir.empty()) {
                dir = "worlds/" + name;
            }
            const bool absolute = (dir.size() >= 2 && dir[1] == ':') || dir.front() == '/' ||
                                  dir.front() == '\\';
            const std::string resolved = absolute ? dir : gs::AssetPaths::PathOf(dir);
            if (resolved.empty()) {
                out.Print("world.pack 失败: 无法解析输出目录（assets 根不可用，请用绝对路径）");
                return;
            }
            gs::editor::WorldPackStats stats;
            std::string error;
            if (!gs::editor::PackSceneToWorld(*m_Editor->scene, name, resolved, &stats, &error)) {
                out.Print(std::format("world.pack 失败: {}",
                                      error.empty() ? std::string{"未知错误"} : error));
                return;
            }
            m_Editor->projectRefreshSerial++;
            out.Print(std::format(
                "world.pack 完成: {}/{}.world | {} cell（地形段 {} / 实体 {}），写入实体 {} 个"
                "（地形实体 {}，资产复制 {} / 引用 {}），跨 cell 上浮 {}，包体 {} 字节",
                resolved, name, stats.cells, stats.terrainCells, stats.entityCells,
                stats.entities, stats.terrainEntities, stats.terrainAssetsCopied,
                stats.terrainAssetsReferenced, stats.crossCellMoved, stats.packageBytes));
        });
    m_Editor->console.Register(
        "world.open",
        "world.open <世界名|路径>   打开世界进入世界编辑模式（Ctrl+S 回写脏 cell；"
        "如 world.open demo_models 或 worlds/demo_models/demo_models.world）",
        [this](Console& out, const std::vector<std::string>& args) {
            if (args.empty()) {
                out.Print("用法: world.open <世界名|路径>（如 world.open demo_models）");
                return;
            }
            if (!OpenWorldEditor(*m_Editor, args[0])) {
                out.Print(std::format("world.open 失败: {}",
                                      m_Editor->statusError.empty() ? std::string{"未知错误"}
                                                                    : m_Editor->statusError));
                return;
            }
            out.Print(std::format("world.open 完成: {}", m_Editor->worldPath));
        });
    m_Editor->console.Register(
        "world.save",
        "world.save   保存当前世界（只重写有改动的脏 cell）",
        [this](Console& out, const std::vector<std::string>& args) {
            (void)args;
            if (m_Editor->worldHost == nullptr) {
                out.Print("world.save: 当前不在世界模式");
                return;
            }
            std::string error;
            if (!SaveWorld(*m_Editor, &error)) {
                out.Print(std::format("world.save 失败: {}",
                                      error.empty() ? std::string{"未知错误"} : error));
                return;
            }
            out.Print(std::format("world.save 完成: {}", m_Editor->worldPath));
        });
    m_Editor->console.Register(
        "world.close",
        "world.close   退出世界编辑模式并清空场景",
        [this](Console& out, const std::vector<std::string>& args) {
            (void)args;
            if (m_Editor->worldHost == nullptr) {
                out.Print("world.close: 当前不在世界模式");
                return;
            }
            CloseWorldEditor(*m_Editor);
            NewScene(*m_Editor);
            out.Print("world.close 完成");
        });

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
    // M16.5：世界面板可见性与流送参数（必须在下面的 --world 打开世界之前填好，
    // OpenWorldEditor 会用 ctx.worldStreamConfig 构造 WorldHost）。
    m_Editor->showWorld = m_Settings.showWorld;
    m_Editor->showTerrain = m_Settings.showTerrain;
    // M17.6：恢复上次会话的地形笔刷参数（TerrainPanel 改动经 ctx.terrainEdit 回写，OnDetach 保存）。
    {
        TerrainEditConfig terrainCfg;
        terrainCfg.brush = static_cast<BrushType>(m_Settings.terrainBrush);
        terrainCfg.radius = m_Settings.terrainRadius;
        terrainCfg.strength = m_Settings.terrainStrength;
        terrainCfg.flattenHeight = m_Settings.terrainFlattenHeight;
        terrainCfg.flattenUseSampledHeight = m_Settings.terrainFlattenUseSampledHeight;
        terrainCfg.layerIndex = m_Settings.terrainLayerIndex;
        m_Editor->terrainEdit.SetConfig(terrainCfg);
    }
    m_Editor->worldStreamConfig = m_Settings.ToStreamConfig();

    bool openedInitial = false;
    if (!m_InitialWorldPath.empty()) {
        // M16.4：--world=<.world> 直接进入世界编辑模式（失败回退默认场景）。
        if (!OpenWorldEditor(*m_Editor, m_InitialWorldPath)) {
            GS_LOG_WARN("编辑器: --world={} 打开失败，回退到普通场景", m_InitialWorldPath);
        } else {
            openedInitial = true;
        }
    }
    if (!openedInitial && !m_InitialScenePath.empty()) {
        // R2.4 统一打开入口：--open 也按扩展名识别 .world。
        if (IsWorldFilePath(m_InitialScenePath)) {
            openedInitial = OpenWorldEditor(*m_Editor, m_InitialScenePath);
        } else {
            openedInitial = m_Editor->files.OpenInitial(m_InitialScenePath, &ctx.resources);
        }
    } else if (!openedInitial && !m_Settings.lastScene.empty()) {
        openedInitial = m_Editor->files.Open(m_Settings.lastScene, &ctx.resources);
        if (!openedInitial) {
            GS_LOG_WARN("编辑器: 上次打开的场景 '{}' 已无法打开，回退到默认场景", m_Settings.lastScene);
        }
    }
    if (!openedInitial) {
        (void)m_Editor->files.OpenInitial({}, &ctx.resources);
    }
    // R2.4：统一入口——任何打开方式（--world / --open / lastScene / 默认场景）都绑定组件地形系统。
    EnsureTerrainSystem(*m_Editor);
    // 启动时撤销栈为空且与存档点一致（Revision 0 == SavedRevision 0）→ 干净的未修改态。

    // ⑦ 场景视图渲染器（需要 GL 上下文；OnAttach 时已就绪）+ 恢复上次相机（M4.4）
    m_SceneViewPanel.Init(*m_Editor);
    // R2 验收修复：恢复上次会话的场景视图相机参数（渲染设置面板可调，OnDetach 写回）。
    {
        SceneCameraSettings sceneCamera;
        sceneCamera.fovDegrees = m_Settings.sceneCameraFov;
        sceneCamera.nearPlane = m_Settings.sceneCameraNear;
        sceneCamera.farPlane = m_Settings.sceneCameraFar;
        sceneCamera.orbitMaxDistance = m_Settings.sceneCameraOrbitMaxDistance;
        m_SceneViewPanel.SetSceneCameraSettings(sceneCamera);
    }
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

    // S4.5：脚本热重载（项目模式自动监视 <project>/scripts/Scripts.csproj）。
    {
#if defined(_DEBUG)
        const std::string buildConfig = "Debug";
#else
        const std::string buildConfig = "Release";
#endif
        std::string scriptsDir;
        std::string csproj;
        std::string builtDll;
        if (m_ProjectMode.active) {
            scriptsDir = m_ProjectMode.projectDir + "/scripts";
            csproj = scriptsDir + "/Scripts.csproj";
            builtDll = m_ProjectMode.projectDir + "/build/" + buildConfig + "/Scripts.dll";
        }
        if (!csproj.empty() && FileSystem::Exists(csproj)) {
            const std::string staged = ImGuiBackend::ExeDirectory() + "/ScriptsHot.dll";
            m_ScriptHotReload.Configure(scriptsDir, csproj, buildConfig, builtDll, staged);
            m_Editor->scriptHotReloadStatus = m_ScriptHotReload.Status();
            GS_LOG_INFO("编辑器: 脚本热重载已监视 '{}'（{} 配置，默认停播后重载）", scriptsDir,
                        buildConfig);
        } else {
            m_Editor->scriptHotReloadStatus =
                csproj.empty() ? "未配置脚本工程（项目模式自动启用 scripts/Scripts.csproj）"
                               : "未找到 scripts/Scripts.csproj";
        }
    }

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

void EditorLayer::RenderCheckAttach(EngineContext& ctx) {
    m_Editor = std::make_unique<EditorContext>(ctx);
    // 无编辑器叠加层：选中为空（选中框/十字自然不画）、物理线框关、无 ImGui。
    m_Editor->physicsWireframeVisible = false;

    // ---- M16.3/R2.4 世界模式（--rendercheck-world / --worldwalk）：空场景 + WorldHost 流送挂载 ----
    // 地形数据走统一组件口径：旧包 TERRAIN 段离线抽取为 assets/terrains/<name>/，场景注入
    // 1 个 Terrain 组件实体，TerrainSystem 显式开启流送（保留走查/流送回归覆盖）。
    if (m_RenderCheck.WorldMode()) {
        if (!m_Editor->files.New() || m_Editor->scene == nullptr) {
            GS_LOG_ERROR("rendercheck: 世界模式无法初始化空场景");
            ctx.window.RequestClose();
            return;
        }
        const std::string worldPath = ResolveRenderCheckWorldPath(m_RenderCheck.worldPath);
        std::string worldName = worldPath;
        {
            const std::size_t slash = worldName.find_last_of("/\\");
            if (slash != std::string::npos) {
                worldName = worldName.substr(slash + 1);
            }
            const std::size_t dot = worldName.find_last_of('.');
            if (dot != std::string::npos) {
                worldName = worldName.substr(0, dot);
            }
            if (worldName.empty()) {
                worldName = "world";
            }
        }
        WorldTerrainOpenInfo terrainInfo;
        std::string terrainError;
        if (!PrepareWorldTerrainForOpen(worldPath, worldName, &terrainInfo, &terrainError)) {
            GS_LOG_ERROR("rendercheck: 世界地形准备失败: {}", terrainError);
            ctx.window.RequestClose();
            return;
        }

        m_WorldHost = std::make_unique<gs::WorldHost>();
        m_WorldHost->SetTerrainExtractCallback(
            [](const gs::CellCoord&, const gs::TerrainTileData&) {});
        if (!m_WorldHost->Open(worldPath, *m_Editor->scene, &ctx.resources)) {
            GS_LOG_ERROR("rendercheck: 世界打开失败: {}", worldPath);
            m_WorldHost.reset();
            ctx.window.RequestClose();
            return;
        }
        if (terrainInfo.injectTerrainEntity) {
            gs::Entity& terrainEntity = m_Editor->scene->CreateEntity(worldName, "terrain");
            terrainEntity.transform.SetLocalPosition(glm::vec3{0.0f, 0.0f, 0.0f});
            gs::Terrain& component = terrainEntity.Add<gs::Terrain>();
            component.assetPath = terrainInfo.assetRel;
            component.tileMin = terrainInfo.tileMin;
            component.tileMax = terrainInfo.tileMax;
            component.gridOffset = gs::CellCoord{0, 0};
        }
        m_TerrainSystem = std::make_unique<gs::TerrainSystem>();
        m_TerrainSystem->Bind(*m_Editor->scene, &ctx.resources);
        m_TerrainSystem->SetStreamingEnabled(true);
        const bool applyLodScene =
            (m_RenderCheck.lodScene == "corner" || m_RenderCheck.lodScene == "lod2") &&
            !m_RenderCheck.Walk();
        gs::TerrainLodConfig lodConfig;
        lodConfig.forceLod0 = m_RenderCheck.forceTerrainLod0;
        if (applyLodScene && m_RenderCheck.lodScene == "lod2") {
            // 级差阈值收紧到 ring≤1 LOD0：corner 锚点下其余 3 chunk(ring=2) 落 LOD2。
            lodConfig.lod0MaxRing = 1;
            lodConfig.lod1MaxRing = 1;
        }
        m_TerrainSystem->SetConfig(lodConfig);

        // 走查路径：世界 cell 网格 XZ 包围盒内缩 6 m，对角匀速穿越。
        float minX = 1.0e9f;
        float minZ = 1.0e9f;
        float maxX = -1.0e9f;
        float maxZ = -1.0e9f;
        for (const gs::WorldCellEntry& entry : m_WorldHost->Index().cells) {
            minX = std::min(minX, static_cast<float>(entry.coord.x) * gs::kWorldCellSize);
            minZ = std::min(minZ, static_cast<float>(entry.coord.y) * gs::kWorldCellSize);
            maxX = std::max(maxX, static_cast<float>(entry.coord.x + 1) * gs::kWorldCellSize);
            maxZ = std::max(maxZ, static_cast<float>(entry.coord.y + 1) * gs::kWorldCellSize);
        }
        // 走查路径：从地形夹具东北角斜向穿越地形覆盖区（[-32,32]² 内缩 0.5 m 起，终点约
        // (-19.8,-19.8)，并钳在世界内）。默认环半径 3 cell：全程相机位于地形覆盖的 4×4 cell 内
        // → 16 块地形 patch 始终在加载环内（最重渲染负载，环边界不会露出未加载的远处地形缺块）；
        // 环边界外空 cell 随相机进出：末段相机进入西南角 cell (-2,-2) 停留数秒，使东北侧远端
        // cell 超卸载环+延迟后真正卸载（验证进出无残影）。终点不贴角点，末段视野仍以地形为主。
        const float halfExtent = gs::kTerrainWorldExtent * 0.5f - 0.5f;
        const float endExtent = halfExtent * 0.63f;
        m_WalkStartPos = glm::vec3{std::min(maxX - 0.5f, halfExtent), 0.0f,
                                   std::min(maxZ - 0.5f, halfExtent)};
        m_WalkEndPos = glm::vec3{std::max(minX + 0.5f, -endExtent), 0.0f,
                                 std::max(minZ + 0.5f, -endExtent)};
        m_WalkPathReady = true;

        m_SceneViewPanel.Init(*m_Editor);
        m_SceneViewPanel.SetViewMode(SceneViewPanel::ViewMode::ThreeD);
        m_SceneViewPanel.SetForcedViewport(m_RenderCheck.width, m_RenderCheck.height);
        m_SceneViewPanel.SetForceSceneCamera(true);
        if (!m_RenderCheck.lodScene.empty()) {
            if (applyLodScene) {
                m_RenderCameraOverride = true;
                m_RenderCameraPos = glm::vec3{26.0f, 16.0f, 26.0f}; // 锚点 cell (1,1) 看原点
                m_RenderCameraTarget = glm::vec3{0.0f, 0.0f, 0.0f};
                m_SceneViewPanel.SetFreeCamera(m_RenderCameraPos, m_RenderCameraTarget);
            } else {
                GS_LOG_WARN("rendercheck: 忽略 --lod-scene={}（仅支持 corner/lod2 且仅限世界哈希模式）",
                            m_RenderCheck.lodScene);
            }
        }
        if (m_RenderCheck.Walk() && !m_RenderCheck.walkOutDir.empty()) {
            if (!gs::FileSystem::CreateDirectories(m_RenderCheck.walkOutDir)) {
                GS_LOG_WARN("worldwalk: 截图目录不可用: {}", m_RenderCheck.walkOutDir);
            }
        }
        m_WalkPhase = 0;
        m_WalkWarmFrames = 0;
        m_WalkStableFrames = 0;
        m_WalkFrames = 0;
        m_WalkShots = 0;
        m_WalkOver50 = 0;
        m_WalkElapsed = 0.0;
        m_WalkMaxMs = 0.0;
        m_WalkSumMs = 0.0;
        m_WalkNextShot = m_RenderCheck.walkInterval;
        m_WalkPendingShotTime = 0.0f;
        m_WalkShotPending = false;
        m_WalkHasLast = false;
        m_WorldSettled = false;
        m_WorldStableFrames = 0;
        m_WorldWarmFrames = 0;
        m_Ready = true;
        GS_LOG_INFO(
            "rendercheck: 世界={} 视图=3D（流送挂载） 分辨率={}x{} | 地形LOD0强制={} | {} | {}",
            worldPath, m_RenderCheck.width, m_RenderCheck.height,
            m_RenderCheck.forceTerrainLod0 ? "开（TerrainSystem 强制全 tile LOD0）" : "关",
            m_RenderCameraOverride
                ? std::format("LOD场景={} 相机=({:.1f},{:.1f},{:.1f})→({:.1f},{:.1f},{:.1f})",
                              m_RenderCheck.lodScene, m_RenderCameraPos.x, m_RenderCameraPos.y,
                              m_RenderCameraPos.z, m_RenderCameraTarget.x,
                              m_RenderCameraTarget.y, m_RenderCameraTarget.z)
                : std::string{"LOD场景=默认"},
            m_RenderCheck.Walk()
                ? std::format("走查 {:.1f}s（采样间隔 {:.1f}s，输出 {}）", m_RenderCheck.walkSeconds,
                              m_RenderCheck.walkInterval,
                              m_RenderCheck.walkOutDir.empty() ? std::string{"(不截图)"}
                                                               : m_RenderCheck.walkOutDir)
                : std::format("取第 {} 帧（流送收敛后开始计帧）", m_RenderCheck.frame));
        return;
    }

    if (!m_Editor->files.OpenInitial(m_RenderCheck.scenePath, &ctx.resources) ||
        m_Editor->scene == nullptr) {
        GS_LOG_ERROR("rendercheck: 场景打开失败: {}", m_InitialScenePath);
        ctx.window.RequestClose();
        return;
    }
    m_SceneViewPanel.Init(*m_Editor);

    // R2.4：纯 .scene 若含 Terrain 组件，同样绑定组件模式 TerrainSystem（默认关流送全驻留），
    // 并在计帧前等其驻留收敛（让「新建地形→雕刻→保存→rendercheck」可验证）。
    {
        bool hasTerrainComponent = false;
        m_Editor->scene->ForEach<gs::Terrain>(
            [&hasTerrainComponent](Entity&, gs::Terrain&) { hasTerrainComponent = true; });
        if (hasTerrainComponent) {
            m_TerrainSystem = std::make_unique<gs::TerrainSystem>();
            m_TerrainSystem->Bind(*m_Editor->scene, &ctx.resources);
            m_TerrainSystem->SetStreamingEnabled(false);
            gs::TerrainLodConfig lodConfig;
            lodConfig.forceLod0 = m_RenderCheck.forceTerrainLod0;
            m_TerrainSystem->SetConfig(lodConfig);
            m_WorldSettled = false;
            m_WorldWarmFrames = 0;
        }
    }

    // 视图模式：显式 2d/3d，或 auto = 场景存在 Camera 实体 → 3D（用该相机），否则 2D 默认视角。
    std::string view = m_RenderCheck.view;
    if (view != "auto" && view != "2d" && view != "3d") {
        GS_LOG_WARN("rendercheck: 无法识别的 --view={}（支持 auto/2d/3d），按 auto 处理", view);
        view = "auto";
    }
    bool auto3D = false;
    if (view == "auto") {
        m_Editor->scene->ForEachEntity([&auto3D](Entity& entity) {
            if (entity.Get<Camera>() != nullptr) {
                auto3D = true;
            }
        });
    }
    const bool view3D = (view == "3d") || (view == "auto" && auto3D);
    m_SceneViewPanel.SetViewMode(view3D ? SceneViewPanel::ViewMode::ThreeD
                                        : SceneViewPanel::ViewMode::TwoD);
    m_SceneViewPanel.SetForcedViewport(m_RenderCheck.width, m_RenderCheck.height);
    m_SceneViewPanel.SetForceSceneCamera(true);
    // 阴影/后处理/调试视图/合光上限一律用默认构造值（不读 editor.settings.json），保证基线可复现。
    m_Ready = true;
    GS_LOG_INFO("rendercheck: 场景={} 视图={} 分辨率={}x{} 取第 {} 帧 | 编辑态静态/默认渲染设置",
                m_RenderCheck.scenePath, view3D ? "3D（场景相机）" : "2D（默认视角）",
                m_RenderCheck.width, m_RenderCheck.height, m_RenderCheck.frame);
}

void EditorLayer::CompleteRenderCheckReadback() {
    m_RenderCheckDone = true;
    m_RenderCheckPending = false;
    std::vector<gs::u8> pixels;
    if (!m_SceneViewPanel.ReadbackFrame(pixels)) {
        GS_LOG_ERROR("rendercheck: 帧回读失败（FBO 无效或后端不支持）");
    } else {
        const gs::u64 hash = HashPixels(pixels);
        const std::string hex = FormatHash(hash);
        const std::string& source =
            (m_WorldHost != nullptr) ? m_RenderCheck.worldPath : m_RenderCheck.scenePath;
        GS_LOG_INFO(
            "RENDERCHECK scene={} api={} view={} frame={} size={}x{} pixels={} hash={}", source,
            ToString(m_Ctx->api), m_SceneViewPanel.Is3DView() ? "3d" : "2d", m_RenderCheck.frame,
            m_RenderCheck.width, m_RenderCheck.height, pixels.size(), hex);
        if (!m_RenderCheck.outputPath.empty()) {
            if (WriteBmp(m_RenderCheck.outputPath, m_RenderCheck.width, m_RenderCheck.height,
                         pixels)) {
                GS_LOG_INFO("rendercheck: 已写出 {}", m_RenderCheck.outputPath);
            } else {
                GS_LOG_WARN("rendercheck: BMP 写出失败 {}", m_RenderCheck.outputPath);
            }
        }
    }
    if (m_Ctx != nullptr) {
        m_Ctx->window.RequestClose();
    }
}

void EditorLayer::UpdateWorldHash() {
    if (m_WorldHost == nullptr || m_Editor == nullptr || m_Editor->scene == nullptr) {
        return;
    }
    if (m_WorldSettled) {
        return; // 收敛后冻结调度器：画面只取决于已挂载场景，保证逐帧一致
    }
    ++m_WorldWarmFrames;
    const glm::vec3 anchor =
        m_RenderCameraOverride ? m_RenderCameraPos : ActiveCameraAnchor(*m_Editor->scene);
    m_WorldHost->Update(anchor, 1.0f / 60.0f);
    if (m_TerrainSystem != nullptr) {
        m_TerrainSystem->Update(1.0f / 60.0f, anchor);
    }
    const gs::StreamStats& stats = m_WorldHost->Stats();
    const bool terrainSettled = m_TerrainSystem == nullptr || m_TerrainSystem->IsSettled();
    if (StreamSettled(stats) && terrainSettled) {
        ++m_WorldStableFrames;
    } else {
        m_WorldStableFrames = 0;
    }
    if (m_WorldStableFrames >= 3) {
        m_WorldSettled = true;
        GS_LOG_INFO(
            "rendercheck: 世界流送收敛（预热 {} 帧，已挂载 {} cell / {} 实体，IO 失败 {}，挂载失败 {}）",
            m_WorldWarmFrames, stats.stateCounts[static_cast<int>(gs::CellState::Mounted)],
            m_WorldHost->MountedEntityCount(), stats.totalIoFailed, stats.totalMountFailed);
        if (m_TerrainSystem != nullptr) {
            const gs::TerrainSystem::TerrainStats& ts = m_TerrainSystem->Stats();
            std::string rings;
            for (const auto& [ring, count] : ts.ringTileCounts) {
                rings += std::format("{}{}:{}", rings.empty() ? "" : ",", ring, count);
            }
            GS_LOG_INFO(
                "rendercheck: 地形LOD收敛（驻留 {} tile | LOD {}/{}/{} | 顶点 {} 索引 {} | "
                "环 tile[{}] | 锚点 ({},{}) | 累计替换 {} 丢弃 {}）",
                ts.residentTiles, ts.lodCounts[0], ts.lodCounts[1], ts.lodCounts[2],
                ts.totalVertices, ts.totalIndices, rings, ts.anchorCell.x, ts.anchorCell.y,
                ts.completedRebuilds, ts.staleDrops);
        }
        return;
    }
    if (stats.totalIoFailed > 0 || stats.totalMountFailed > 0 || m_WorldWarmFrames >= 900) {
        GS_LOG_ERROR(
            "rendercheck: 世界流送未收敛（预热 {} 帧，IO 失败 {}，挂载失败 {}，LOD 收敛={} 待重建 {}）",
            m_WorldWarmFrames, stats.totalIoFailed, stats.totalMountFailed,
            terrainSettled ? "是" : "否",
            m_TerrainSystem != nullptr ? m_TerrainSystem->Stats().pendingRebuilds : 0);
        m_RenderCheckDone = true;
        if (m_Ctx != nullptr) {
            m_Ctx->window.RequestClose();
        }
    }
}

void EditorLayer::UpdateWorldWalk(float dt) {
    if (m_WorldHost == nullptr || m_Editor == nullptr || m_Editor->scene == nullptr ||
        !m_WalkPathReady) {
        return;
    }
    // 上一帧渲染后的截图请求：在下一帧开头回读（与 rendercheck 回读同口径：上一帧已 EndFrame）。
    if (m_WalkShotPending) {
        m_WalkShotPending = false;
        std::vector<gs::u8> pixels;
        if (!m_SceneViewPanel.ReadbackFrame(pixels)) {
            GS_LOG_ERROR("worldwalk: 截图回读失败（t={:.1f}s）", m_WalkPendingShotTime);
        } else {
            const gs::u64 hash = HashPixels(pixels);
            if (!m_RenderCheck.walkOutDir.empty()) {
                const std::string path =
                    m_RenderCheck.walkOutDir +
                    std::format("/walk_{:03d}.bmp", m_WalkShots + 1);
                if (WriteBmp(path, m_RenderCheck.width, m_RenderCheck.height, pixels)) {
                    GS_LOG_INFO("WORLDWALK 截图 #{} t={:.1f}s -> {} hash={}", m_WalkShots + 1,
                                m_WalkPendingShotTime, path, FormatHash(hash));
                } else {
                    GS_LOG_WARN("worldwalk: BMP 写出失败 {}", path);
                }
            } else {
                GS_LOG_INFO("WORLDWALK 截图 #{} t={:.1f}s hash={}", m_WalkShots + 1,
                            m_WalkPendingShotTime, FormatHash(hash));
            }
            ++m_WalkShots;
        }
    }

    const auto walkPoseAt = [this](float t, glm::vec3& outPos, glm::vec3& outTarget) {
        const glm::vec3 delta = m_WalkEndPos - m_WalkStartPos;
        const float lenXZ = std::sqrt(delta.x * delta.x + delta.z * delta.z);
        const glm::vec3 dir = lenXZ > 1.0e-5f
                                  ? glm::vec3{delta.x / lenXZ, 0.0f, delta.z / lenXZ}
                                  : glm::vec3{1.0f, 0.0f, 0.0f};
        const glm::vec3 p = m_WalkStartPos + delta * t;
        outPos = glm::vec3{p.x, gs::TerrainHeight(p.x, p.z) + 10.0f, p.z};
        const glm::vec3 ahead = p + dir * 10.0f;
        outTarget = glm::vec3{ahead.x, gs::TerrainHeight(ahead.x, ahead.z) + 0.5f, ahead.z};
    };

    if (m_WalkPhase == 0) {
        // 预热：锚点固定在起点，等流送收敛 + 稳定若干帧（管线/贴图/阴影首帧开销不计入走查）。
        glm::vec3 pos{0.0f, 0.0f, 0.0f};
        glm::vec3 target{0.0f, 0.0f, 1.0f};
        walkPoseAt(0.0f, pos, target);
        m_SceneViewPanel.SetFreeCamera(pos, target);
        m_WorldHost->Update(pos, 1.0f / 60.0f);
        if (m_TerrainSystem != nullptr) {
            m_TerrainSystem->Update(1.0f / 60.0f, pos);
        }
        const gs::StreamStats& stats = m_WorldHost->Stats();
        const bool terrainSettled =
            m_TerrainSystem == nullptr || m_TerrainSystem->IsSettled();
        if (StreamSettled(stats) && terrainSettled) {
            ++m_WalkStableFrames;
        } else {
            m_WalkStableFrames = 0;
        }
        ++m_WalkWarmFrames;
        if (m_WalkStableFrames >= 30) {
            m_WalkPhase = 1;
            m_WalkElapsed = 0.0;
            m_WalkMaxMs = 0.0;
            m_WalkSumMs = 0.0;
            m_WalkFrames = 0;
            m_WalkOver50 = 0;
            m_WalkNextShot = m_RenderCheck.walkInterval;
            m_WalkHasLast = false;
            m_WalkLastUpdate = std::chrono::steady_clock::now();
            GS_LOG_INFO(
                "WORLDWALK 预热完成（{} 帧，已挂载 {} cell / {} 实体），开始 {:.1f}s 匀速穿越: "
                "({:.1f}, {:.1f}) -> ({:.1f}, {:.1f})",
                m_WalkWarmFrames, stats.stateCounts[static_cast<int>(gs::CellState::Mounted)],
                m_WorldHost->MountedEntityCount(), m_RenderCheck.walkSeconds, m_WalkStartPos.x,
                m_WalkStartPos.z, m_WalkEndPos.x, m_WalkEndPos.z);
        } else if (stats.totalIoFailed > 0 || stats.totalMountFailed > 0 ||
                   m_WalkWarmFrames >= 900) {
            GS_LOG_ERROR("worldwalk: 预热未收敛（{} 帧，IO 失败 {}，挂载失败 {}）", m_WalkWarmFrames,
                         stats.totalIoFailed, stats.totalMountFailed);
            m_WalkPhase = 2;
            m_RenderCheckDone = true;
            if (m_Ctx != nullptr) {
                m_Ctx->window.RequestClose();
            }
        }
        return;
    }
    if (m_WalkPhase != 1) {
        return;
    }

    // 匀速穿越：以真实时钟推进相机路径，逐帧统计帧间隔（含上一帧 Update+Render+呈现）。
    const auto now = std::chrono::steady_clock::now();
    const double deltaMs = std::chrono::duration<double, std::milli>(now - m_WalkLastUpdate).count();
    m_WalkLastUpdate = now;
    if (m_WalkHasLast) {
        m_WalkElapsed += deltaMs * 0.001;
        m_WalkSumMs += deltaMs;
        m_WalkMaxMs = std::max(m_WalkMaxMs, deltaMs);
        ++m_WalkFrames;
        if (deltaMs > 50.0) {
            ++m_WalkOver50;
            GS_LOG_WARN("WORLDWALK 慢帧: t={:.2f}s {:.1f}ms（>50ms）", m_WalkElapsed, deltaMs);
        }
    } else {
        m_WalkHasLast = true;
    }

    const double duration = std::max(1.0e-3, static_cast<double>(m_RenderCheck.walkSeconds));
    const float t = std::min(static_cast<float>(m_WalkElapsed / duration), 1.0f);
    glm::vec3 pos{0.0f, 0.0f, 0.0f};
    glm::vec3 target{0.0f, 0.0f, 1.0f};
    walkPoseAt(t, pos, target);
    m_SceneViewPanel.SetFreeCamera(pos, target);
    const float stepDt = std::isfinite(dt) && dt > 0.0f ? dt : (1.0f / 60.0f);
    m_WorldHost->Update(pos, stepDt);
    if (m_TerrainSystem != nullptr) {
        m_TerrainSystem->Update(stepDt, pos);
    }

    const gs::StreamStats& stats = m_WorldHost->Stats();
    if (m_WalkElapsed >= duration) {
        const double avg = m_WalkFrames > 0 ? m_WalkSumMs / static_cast<double>(m_WalkFrames) : 0.0;
        GS_LOG_INFO(
            "WORLDWALK 完成: 时长={:.2f}s 帧={} 平均={:.2f}ms 最大={:.2f}ms 超50ms={} 截图={} | "
            "末态 cell mounted={} 卸载累计={} IO 失败={} 挂载失败={}",
            m_WalkElapsed, m_WalkFrames, avg, m_WalkMaxMs, m_WalkOver50, m_WalkShots,
            stats.stateCounts[static_cast<int>(gs::CellState::Mounted)], stats.totalUnmounted,
            stats.totalIoFailed, stats.totalMountFailed);
        m_WalkPhase = 2;
        m_RenderCheckDone = true;
        if (m_Ctx != nullptr) {
            m_Ctx->window.RequestClose();
        }
        return;
    }

    // 按穿越时间等间隔排截图（最后一帧不排；请求在下一帧开头回读写出）。
    while (static_cast<double>(m_WalkNextShot) <= m_WalkElapsed + 1.0e-6 &&
           static_cast<double>(m_WalkNextShot) <= duration) {
        m_WalkPendingShotTime = m_WalkNextShot;
        m_WalkShotPending = true;
        m_WalkNextShot += m_RenderCheck.walkInterval;
    }
}

void EditorLayer::OnDetach() {
    // M16.0：帧哈希模式不写设置、不碰 imgui，只按逆序释放渲染资源。
    if (m_RenderCheck.Active()) {
        if (m_Editor != nullptr) {
            TeardownPlayPhysics(*m_Editor);
        }
        ConsolePanel::ShutdownLogCapture();
        m_SceneViewPanel.Shutdown();
        // 地形 LOD worker 先于宿主停止；随后宿主卸载已挂载 cell 的实体与自建地形网格。
        if (m_TerrainSystem != nullptr) {
            m_TerrainSystem->Unbind();
            m_TerrainSystem.reset();
        }
        if (m_WorldHost != nullptr) {
            m_WorldHost->Close();
            m_WorldHost.reset();
        }
        m_Editor.reset();
        ModelCache::Clear();
        PrimitiveMeshCache::Clear();
        m_Ready = false;
        Layer::OnDetach();
        return;
    }
    // 逆序清理（方案书 §2.3）：
    //   存设置 → 摘事件钩子 + 恢复输入 → 注销日志接收器 → 释放 FBO/渲染器 → 关 ImGui（GL 上下文仍活）
    //   → 释放服务集合。
    SaveSettings();
    if (m_Editor != nullptr) {
        TeardownPlayPhysics(*m_Editor);
        if (m_Editor->worldHost != nullptr) {
            CloseWorldEditor(*m_Editor);
        }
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
    settings.showWorld = m_Editor->showWorld;
    settings.showTerrain = m_Editor->showTerrain;
    // R2 验收修复：场景视图相机参数（渲染设置面板可调）。
    {
        const SceneCameraSettings cam = m_SceneViewPanel.GetSceneCameraSettings();
        settings.sceneCameraFov = cam.fovDegrees;
        settings.sceneCameraNear = cam.nearPlane;
        settings.sceneCameraFar = cam.farPlane;
        settings.sceneCameraOrbitMaxDistance = cam.orbitMaxDistance;
    }
    // M17.6：地形笔刷参数（地形面板可调，随设置持久化）。
    const TerrainEditConfig& terrainCfg = m_Editor->terrainEdit.Config();
    settings.terrainBrush = static_cast<int>(terrainCfg.brush);
    settings.terrainRadius = terrainCfg.radius;
    settings.terrainStrength = terrainCfg.strength;
    settings.terrainFlattenHeight = terrainCfg.flattenHeight;
    settings.terrainFlattenUseSampledHeight = terrainCfg.flattenUseSampledHeight;
    settings.terrainLayerIndex = terrainCfg.layerIndex;
    // M16.5：世界流送参数（世界打开时以 WorldHost 当前生效值为准，双保险同步）。
    if (m_Editor->worldHost != nullptr) {
        m_Editor->worldStreamConfig = m_Editor->worldHost->Config();
    }
    settings.SetStreamConfig(m_Editor->worldStreamConfig);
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
    // M16.0 帧哈希模式：编辑态静态（不驱动组件），第 N 帧渲染完成后的下一帧开头回读。
    // 此时上一帧已经提交（GL 立即可读；VK 的一次性回读命令排在上一帧之后），随后请求关窗。
    if (m_RenderCheck.Active()) {
        if (m_RenderCheckDone) {
            return;
        }
        if (m_WorldHost != nullptr) {
            if (m_RenderCheck.Walk()) {
                UpdateWorldWalk(dt);
            } else {
                UpdateWorldHash();
            }
            if (m_RenderCheckDone || !m_RenderCheckPending) {
                return;
            }
        } else if (m_TerrainSystem != nullptr) {
            if (!m_WorldSettled) {
                const glm::vec3 anchor =
                    m_RenderCameraOverride ? m_RenderCameraPos
                                           : ActiveCameraAnchor(*m_Editor->scene);
                m_TerrainSystem->Update(1.0f / 60.0f, anchor);
                ++m_WorldWarmFrames;
                if (m_TerrainSystem->IsSettled() &&
                    m_TerrainSystem->Stats().residentTiles > 0) {
                    m_WorldSettled = true;
                    const gs::TerrainSystem::TerrainStats& ts = m_TerrainSystem->Stats();
                    GS_LOG_INFO(
                        "rendercheck: 地形驻留收敛（预热 {} 帧，驻留 {} tile，LOD {}/{}/{}）",
                        m_WorldWarmFrames, ts.residentTiles, ts.lodCounts[0], ts.lodCounts[1],
                        ts.lodCounts[2]);
                } else if (m_WorldWarmFrames >= 900) {
                    GS_LOG_ERROR("rendercheck: 地形驻留未收敛（预热 {} 帧）", m_WorldWarmFrames);
                    m_WorldSettled = true;
                }
                return;
            }
            if (!m_RenderCheckPending) {
                return;
            }
        } else if (!m_RenderCheckPending) {
            return;
        }
        CompleteRenderCheckReadback();
        return;
    }
    EditorContext& ctx = *m_Editor;

    // S4.5：脚本热重载（文件监视 → debounce → dotnet build → 立即/停播后安全点重载）。
    if (m_ScriptHotReload.IsConfigured()) {
        const ScriptHotReload::Timing desired =
            ctx.scriptHotReloadImmediate ? ScriptHotReload::Timing::Immediate
                                         : ScriptHotReload::Timing::OnStop;
        if (m_ScriptHotReload.GetTiming() != desired) {
            m_ScriptHotReload.SetTiming(desired);
        }
        (void)m_ScriptHotReload.Update(dt, ctx.play.IsRunning(), ctx.scene);
        ctx.scriptHotReloadStatus = m_ScriptHotReload.Status();
        ctx.scriptHotReloadFailed = m_ScriptHotReload.LastBuildFailed();
    }

    // M17.3/R2.4：地形面板关闭/无组件地形上下文/播放/隐藏场景视图时收起地形笔刷（取消并还原）。
    const bool terrainContext =
        ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode();
    const auto cancelTerrainStroke = [&ctx, terrainContext]() {
        if (!ctx.terrainEdit.IsStroking()) {
            return;
        }
        if (terrainContext) {
            ctx.terrainEdit.CancelStroke(ctx.terrainSystem.get());
        } else {
            ctx.terrainEdit.CancelStroke(ctx.worldHost.get(), ctx.terrainSystem.get());
        }
    };
    if (ctx.terrainEdit.IsEnabled() && (!ctx.showTerrain || !terrainContext)) {
        cancelTerrainStroke();
        ctx.terrainEdit.SetEnabled(false);
    }
    if (ctx.terrainEdit.IsStroking() &&
        (!ctx.showSceneView || !ctx.IsEditable() || !terrainContext)) {
        cancelTerrainStroke();
    }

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

    // M16.4 世界编辑模式：视角切换（进入 3D + 轨道相机并一次性对齐场景相机位姿，不锁场景相机
    // 以便可拖拽视角；离开恢复普通状态）+ 流送更新 + 自动脏追踪 + 选中 cell 常驻；播放期
    // 冻结流送（不提交/不卸载/不标脏）。
    const bool editorWorld = ctx.worldHost != nullptr;
    if (editorWorld != m_EditorWorldActive) {
        if (editorWorld) {
            m_SceneViewPanel.SetViewMode(SceneViewPanel::ViewMode::ThreeD);
            m_SceneViewPanel.SetForceSceneCamera(false);
            m_WorldCameraSyncPending = true;
            m_WorldCameraSyncElapsed = 0.0f;
        } else {
            m_SceneViewPanel.SetForceSceneCamera(false);
            m_WorldCameraSyncPending = false;
        }
        m_EditorWorldActive = editorWorld;
    }
    if (ctx.worldHost != nullptr) {
        if (!ctx.play.IsRunning()) {
            // 首次进入世界：相机实体通常随首个 cell 挂载，挂上后把轨道相机对齐到场景相机位姿，
            // 使打开世界的初始画面与原场景一致；之后用户可自由环绕/飞行（仅同步一次，超时放弃）。
            if (m_WorldCameraSyncPending) {
                m_WorldCameraSyncElapsed += std::isfinite(dt) && dt > 0.0f ? dt : (1.0f / 60.0f);
                if (gs::Entity* cameraEntity = gs::Camera::FindActive(*ctx.scene)) {
                    const glm::mat4 world = cameraEntity->transform.WorldMatrix();
                    glm::vec3 forward{-world[2]};
                    if (glm::length(forward) > 1.0e-5f) {
                        m_SceneViewPanel.SetOrbitPoseFromDirection(
                            cameraEntity->transform.WorldPosition3D(), glm::normalize(forward), 6.5f);
                        m_WorldCameraSyncPending = false;
                        GS_LOG_INFO("世界编辑: 视角已对齐场景相机 '{}'（之后用 Alt+左键 / 右键 / 中键 / 滚轮调整视角）",
                                    cameraEntity->name);
                    }
                } else if (m_WorldCameraSyncElapsed > 3.0f) {
                    m_WorldCameraSyncPending = false; // 世界内没有相机实体或加载过慢：保持默认轨道视角
                }
            }
            // 流送锚点 = 视图实际相机位置（轨道/飞行后的位置），不能再用场景相机实体：
            // 实体所在 cell 可能被卸载，锚点会掉回原点导致流送打转。
            const glm::vec3 anchor = m_SceneViewPanel.ViewCameraPosition3D();
            const float stepDt = std::isfinite(dt) && dt > 0.0f ? dt : (1.0f / 60.0f);
            ctx.worldHost->Update(anchor, stepDt);
            (void)ctx.worldHost->SyncAfterEdit();
            ctx.worldHost->SyncSelectionPins(ctx.selection.All());
        } else {
            ctx.worldHost->SetFrozen(true);
        }
    }
    // R2.4：组件地形系统每帧驱动（纯 .scene 与 .world 统一，无世界模式分叉）：
    // 选中带 Terrain 组件的实体 → 设为活动地形（切换时取消进行中的 stroke）；默认关流送全驻留。
    if (ctx.terrainSystem != nullptr && ctx.terrainSystem->IsComponentMode()) {
        gs::Entity* selected = ctx.scene->Find(ctx.selection.Primary());
        const EntityId target =
            (selected != nullptr && selected->Get<gs::Terrain>() != nullptr) ? selected->id
                                                                             : EntityId{};
        if (ctx.terrainSystem->ActiveTerrainEntity() != target) {
            if (ctx.terrainEdit.IsStroking()) {
                ctx.terrainEdit.CancelStroke(ctx.terrainSystem.get());
            }
            ctx.terrainSystem->SetActiveTerrain(target);
        }
        const float stepDt = std::isfinite(dt) && dt > 0.0f ? dt : (1.0f / 60.0f);
        ctx.terrainSystem->Update(stepDt, m_SceneViewPanel.ViewCameraPosition3D());
    }
}

void EditorLayer::OnRender() {
    if (!m_Ready || m_Editor == nullptr) {
        return;
    }
    // M16.0 帧哈希模式：只渲染场景离屏目标（不画编辑器底色与 ImGui）。
    if (m_RenderCheck.Active()) {
        if (m_RenderCheckDone) {
            return;
        }
        m_SceneViewPanel.RenderScene(*m_Editor);
        // 与正常路径一样给窗口默认帧缓冲开一个清底色的默认 pass（不画 ImGui）：
        // VK 侧交换链图像必须经默认 pass 转到 PRESENT 布局才能合法呈现。
        m_Ctx->device.SetViewport(m_Ctx->windowSize);
        m_Ctx->device.SetClearColor(kEditorClearColor);
        m_Ctx->device.Clear();
        // 世界哈希模式：流送收敛后才开始计帧（预热期照常渲染，但帧号不前进）。
        // 非世界场景含地形时同样等地形驻留收敛。
        bool countFrame = true;
        if (m_WorldHost != nullptr) {
            countFrame = !m_RenderCheck.Walk() && m_WorldSettled; // 走查模式不计帧（由 UpdateWorldWalk 驱动）
        } else if (m_TerrainSystem != nullptr) {
            countFrame = m_WorldSettled;
        }
        if (countFrame) {
            ++m_RenderCheckFrame;
            if (m_RenderCheckFrame >= m_RenderCheck.frame) {
                m_RenderCheckPending = true;
            }
        }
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
    m_WorldPanel.Draw(*m_Editor);
    m_TerrainPanel.Draw(*m_Editor);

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
    if (m_RenderCheck.Active()) {
        return false; // 帧哈希模式不接编辑器输入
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
