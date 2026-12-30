#pragma once

#include <memory>
#include <string>

#include "app/EngineContext.h"
#include "editor/core/EditorActions.h"
#include "editor/core/PlayModeController.h"
#include "editor/core/TerrainEdit.h"
#include "editor/core/SceneFileService.h"
#include "editor/core/Selection.h"
#include "editor/core/UndoStack.h"
#include "foundation/Console.h"
#include "framework/Terrain/TerrainSystem.h"
#include "framework/physics/PhysicsSystem2D.h"
#include "framework/physics/PhysicsSystem3D.h"
#include "framework/World/WorldHost.h"
#include "physics/CharacterBridge3D.h"
#include "physics/IPhysicsWorld2D.h"
#include "physics/IPhysicsWorld3D.h"

namespace gs::editor {

// 编辑器服务集合（类比 EngineContext：只放当前阶段真实存在的服务）。
// 面板 / 工具栏只拿它的指针协作，彼此之间不互相引用。
//
// 层次约定：本目录（editor/core）不包含 imgui.h、不依赖 SDL / GL，
// 可以脱离窗口单测（方案书 §2.2 规则 1）。
struct EditorContext {
    explicit EditorContext(EngineContext& engineContext)
        : engine(engineContext), scene(&files.Scene()) {}

    EditorContext(const EditorContext&) = delete;
    EditorContext& operator=(const EditorContext&) = delete;

    EngineContext& engine;

    // ---- 共享服务（M2：文件 + 选中 + 控制台；M3 追加撤销栈 + 播放控制）----
    SceneFileService files;   // 声明在 scene 之前：构造 scene 指针时它已就绪
    Selection selection;      // 选中集（按 EntityId 存）
    UndoStack undo;           // 撤销/重做 + Dirty 存档点（Revision）
    PlayModeController play;  // 原地播放 / 暂停 / 单步 / 停止回滚
    Console console;          // 命令输入面板借用的引擎 Console（不绘制 ConsoleLayer）

    // 播放期 2D 物理（M9.1）/ 3D 物理（M9.3）：world 声明在 system 之前，
    // 保证 system 先析构（把绑定刚体与角色销毁在仍存活的物理世界/桥接内）。
    // M9.6：3D 角色桥接声明在 world3D 之后、system3D 之前（world → bridge → system 析构顺序）。
    std::unique_ptr<IPhysicsWorld2D> physicsWorld2D;
    std::unique_ptr<PhysicsSystem2D> physicsSystem2D;
    std::unique_ptr<IPhysicsWorld3D> physicsWorld3D;
    std::unique_ptr<ICharacterBridge3D> physicsCharacterBridge3D;
    std::unique_ptr<PhysicsSystem3D> physicsSystem3D;

    // 当前编辑场景的便捷指针（= &files.Scene()，全程稳定）。
    Scene* scene = nullptr;

    // ---- M16.4 世界编辑模式（world.open / 打包→打开世界）----
    // worldHost 非空 = 当前编辑的是 .world：内容由 WorldHost 流式挂载进同一个 Scene，
    // 保存走 WorldHost::Save（脏 cell 回写），普通场景保存仍走 files.Save。
    // 声明在 files 之后 → 析构先于场景释放（关闭时销毁挂载实体）。
    std::unique_ptr<gs::WorldHost> worldHost;
    // M17.2：地形 LOD 运行态（后台重建 → 预算内替换）。声明在 worldHost 之后 →
    // 析构时 terrainSystem 先于 worldHost 释放（worker 先停，不触碰宿主）。
    std::unique_ptr<gs::TerrainSystem> terrainSystem;
    // M17.3：地形编辑笔刷与撤销（声明在 terrainSystem 之后 → 先于它析构；不拥有宿主指针）。
    TerrainEdit terrainEdit;
    std::string worldPath; // 当前世界的 .world 绝对路径
    // M16.5：世界流送参数（随 editor.settings.json 持久化；打开世界时传给 WorldHost，
    // 世界面板滑条实时 SetConfig 后回写这里）。未打开世界时也保持有效。
    gs::StreamConfig worldStreamConfig;
    [[nodiscard]] bool IsWorldMode() const noexcept { return worldHost != nullptr; }

    // ---- 面板可见性（「视图」菜单勾选；面板右上角关闭只是隐藏，可再打开）----
    bool showHierarchy = true;
    bool showInspector = true;
    bool showSceneView = true;
    bool showProject = true;
    bool showConsole = true;
    bool showRenderSettings = false; // M15.6 修订：渲染设置浮窗（设置菜单开关；默认隐藏，首次从菜单打开）
    bool showWorld = false;          // R2.4：流送调试浮窗（调试 → 流送；默认隐藏，不随打开世界自动弹出）
    bool showTerrain = false;        // R2.4：地形面板（选中带 Terrain 组件的实体时可编辑；不自动弹出）

    // ---- M3 交互请求与状态（EditorActions 置位、面板/模态框消费）----
    bool requestNewConfirm = false; // 弹「未保存修改，放弃并新建？」
    bool requestSaveAs = false;     // 弹「另存为」输入框
    bool requestOpenScene = false;  // 弹「打开场景」选择框（M4.2）
    bool requestOpenWorld = false;  // 弹「打开世界」选择框（M16.5）
    bool requestFocusSelection = false; // 场景视图下一帧把相机移到选中实体（M4.2 F 键）
    bool anyModalOpen = false;      // 本帧有编辑器模态框打开（快捷键据此让路）
    std::string statusError;        // 最近一次失败提示（状态栏红字；下次成功清空）

    // 场景视图当前缩放（SceneViewPanel 每帧写入；状态栏缩放档位显示读它，M4.3）。
    float sceneViewZoom = 1.0f;
    // 场景视图当前相机/中心快照（SceneViewPanel 每帧写入；World Space 画布创建摆位用，P3-E2）。
    EditorSceneViewInfo sceneView;

    // 物理碰撞体线框显示开关（M9.8：场景视图工具栏「物理线框」与控制台 physics.toggle 共用切换）。
    bool physicsWireframeVisible = true;

    // 项目面板当前选中项（相对 assets/ 的路径；Inspector「使用所选」读它）。
    std::string projectSelection;
    // 文件系统变动计数（另存为成功后 +1）：ProjectPanel 看到变化就清缓存刷新。
    unsigned long long projectRefreshSerial = 0;

    // ---- S4.5 脚本热重载（EditorLayer 每帧回写；菜单/状态栏读）----
    bool scriptHotReloadImmediate = false; // false=停播后重载（默认），true=播放中立即重载
    std::string scriptHotReloadStatus = "未配置脚本工程";
    bool scriptHotReloadFailed = false;

    // 播放期间「允许看、禁止改」：Hierarchy/Inspector/SceneView 拖动/菜单编辑项据此禁用。
    [[nodiscard]] bool IsEditable() const noexcept { return !play.IsRunning(); }

    // Dirty = UndoStack 的 Revision 与存档点不一致（保存/打开/新建时 MarkSaved）。
    [[nodiscard]] bool IsDirty() const noexcept { return undo.IsDirty(); }
};

} // namespace gs::editor
