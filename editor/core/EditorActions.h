#pragma once

#include <string>
#include <vector>

#include "core/Event.h"
#include "framework/Entity.h"

namespace gs::editor {

struct EditorContext;

// ---- 动作表（M4.2）----------------------------------------------------------
// 菜单栏 / 工具栏 / 快捷键三处共用同一份定义：动作名、快捷键、可用条件、执行体。
// 快捷键判定走 OnEvent（物理键 + 自跟踪的 Ctrl/Shift），菜单/工具栏直接调 IsActionEnabled / InvokeAction。
// 本表属 core 层：不含 imgui / SDL / GL。
enum class EditorActionId {
    NewScene,
    OpenScene,
    Save,
    SaveAs,
    Undo,
    Redo,
    Duplicate,
    Delete,
    Play, // 停止态 → 开始播放；暂停态 → 继续
    Pause,
    Step,
    Stop,
    Focus, // 场景视图相机聚焦到选中实体
};

struct EditorActionEntry {
    EditorActionId id;
    const char* label;          // 菜单/工具栏显示名
    const char* shortcutLabel;  // 菜单右侧显示（如 "Ctrl+S"）；无快捷键为空串
    Key key;                    // 物理键（Key::Unknown 表示无快捷键）
    bool ctrl;
    bool shift;
};

[[nodiscard]] const std::vector<EditorActionEntry>& EditorActionTable();
[[nodiscard]] const EditorActionEntry* FindEditorAction(EditorActionId id);

// 当前上下文下该动作是否可执行（播放态/未选中/无可撤销项等都会让它返回 false）。
[[nodiscard]] bool IsActionEnabled(const EditorContext& ctx, EditorActionId id);

// 执行动作（内部再查一次 IsActionEnabled 防御；不可执行时什么都不做）。
void InvokeAction(EditorContext& ctx, EditorActionId id);

// 按物理键 + 修饰键匹配动作表并执行；无论动作是否可用，只要键位命中就返回 true
// （事件归编辑器所有，不再传给下层）。另支持 Ctrl+Shift+Z = 重做。
bool HandleEditorShortcut(EditorContext& ctx, Key key, bool ctrl, bool shift);

// ---- EditorActions ----------------------------------------------------------
// 编辑器「动作层」：菜单 / 快捷键 / 面板按钮与右键菜单 / 控制台命令共用的唯一实现。
// 每个会改场景或文件状态的动作都在这里（且只在这里）负责：
//   - 结构变更前先 FlushPendingDestroy 并截 before 快照，变更后截 after 快照入撤销栈；
//   - 清理 / 同步 Selection 与 UndoStack 的存档点（MarkSaved）；
//   - 维护 statusError（失败时给状态栏红字提示）。
// 面板只调用这些函数，不直接拼命令——避免同一种操作在菜单与右键菜单里行为分叉。
//
// 本文件属 core 层：不含 imgui / SDL / GL。
// 播放被禁止（play.IsRunning()）时，所有编辑类动作直接返回失败，不做任何修改。

// ---- 文件 ----
// 打开场景（相对 assets/ 或绝对路径）。成功：清选中、清撤销栈、标记存档点。
bool OpenScene(EditorContext& ctx, const std::string& path);
// 重新加载当前路径。成功后的清理与 OpenScene 相同。
bool ReloadScene(EditorContext& ctx);
// 新建空场景（内存）：清选中、清撤销栈、标记存档点。
void NewScene(EditorContext& ctx);
// 保存到当前路径；没有路径时返回 false（调用方转 RequestSave）。
bool SaveScene(EditorContext& ctx);
// 另存为（rawInput 规则见 SceneFileService::NormalizeScenePath）；成功后切换路径并标记存档点。
bool SaveSceneAs(EditorContext& ctx, const std::string& rawInput);
// 菜单「新建」入口：有未保存修改 → 置 requestNewConfirm；否则直接 NewScene。
void RequestNewScene(EditorContext& ctx);
// 菜单「保存」入口：有路径 → SaveScene；否则置 requestSaveAs。
void RequestSave(EditorContext& ctx);

// ---- 撤销 / 重做 ----
bool UndoAction(EditorContext& ctx);
bool RedoAction(EditorContext& ctx);

// ---- 实体（全部经撤销栈，返回新实体 id 的动作失败时返回空句柄）----
EntityId CreateEmptyEntity(EditorContext& ctx);
EntityId CreateSpriteEntity(EditorContext& ctx);
bool DeleteEntity(EditorContext& ctx, EntityId id);
EntityId DuplicateEntity(EditorContext& ctx, EntityId id);
bool RenameEntity(EditorContext& ctx, EntityId id, const std::string& newName);
bool SetEntityActive(EditorContext& ctx, EntityId id, bool active);
// 设为根（脱离父级）；拖拽改父走 ReparentEntity。
bool DetachEntityToRoot(EditorContext& ctx, EntityId id);

// 拖拽改父（M4.3）：把 child 挂到 newParent 下（空句柄 = 设为根）。
//   - 拒绝自挂 / 挂到自己的后代（反成环）；
//   - 改父后保持 child 的世界位置不变（按新父世界矩阵逆变换换算 local position）；
//   - 整次操作一条 SceneStructureCommand（一步撤销）。
bool ReparentEntity(EditorContext& ctx, EntityId child, EntityId newParent);

// 把项目面板选中的资源路径引用到当前选中实体的 SpriteRenderer.texturePath（M4.3），
// 立刻回填纹理并登记一条 ComponentFieldCommand（可撤销）。
bool AssignAssetToSelected(EditorContext& ctx, const std::string& assetPath);

// ---- 播放 ----
bool PlayStart(EditorContext& ctx);
void PlayPause(EditorContext& ctx);
void PlayResume(EditorContext& ctx);
void PlayStep(EditorContext& ctx);
bool PlayStop(EditorContext& ctx);

} // namespace gs::editor
