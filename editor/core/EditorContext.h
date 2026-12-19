#pragma once

#include <string>

#include "app/EngineContext.h"
#include "editor/core/PlayModeController.h"
#include "editor/core/SceneFileService.h"
#include "editor/core/Selection.h"
#include "editor/core/UndoStack.h"
#include "foundation/Console.h"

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

    // 当前编辑场景的便捷指针（= &files.Scene()，全程稳定）。
    Scene* scene = nullptr;

    // ---- 面板可见性（「视图」菜单勾选；面板右上角关闭只是隐藏，可再打开）----
    bool showHierarchy = true;
    bool showInspector = true;
    bool showSceneView = true;
    bool showProject = true;
    bool showConsole = true;

    // ---- M3 交互请求与状态（EditorActions 置位、面板/模态框消费）----
    bool requestNewConfirm = false; // 弹「未保存修改，放弃并新建？」
    bool requestSaveAs = false;     // 弹「另存为」输入框
    bool requestOpenScene = false;  // 弹「打开场景」选择框（M4.2）
    bool requestFocusSelection = false; // 场景视图下一帧把相机移到选中实体（M4.2 F 键）
    bool anyModalOpen = false;      // 本帧有编辑器模态框打开（快捷键据此让路）
    std::string statusError;        // 最近一次失败提示（状态栏红字；下次成功清空）

    // 场景视图当前缩放（SceneViewPanel 每帧写入；状态栏缩放档位显示读它，M4.3）。
    float sceneViewZoom = 1.0f;

    // 项目面板当前选中项（相对 assets/ 的路径；Inspector「使用所选」读它）。
    std::string projectSelection;
    // 文件系统变动计数（另存为成功后 +1）：ProjectPanel 看到变化就清缓存刷新。
    unsigned long long projectRefreshSerial = 0;

    // 播放期间「允许看、禁止改」：Hierarchy/Inspector/SceneView 拖动/菜单编辑项据此禁用。
    [[nodiscard]] bool IsEditable() const noexcept { return !play.IsRunning(); }

    // Dirty = UndoStack 的 Revision 与存档点不一致（保存/打开/新建时 MarkSaved）。
    [[nodiscard]] bool IsDirty() const noexcept { return undo.IsDirty(); }
};

} // namespace gs::editor
