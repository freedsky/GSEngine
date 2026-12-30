#pragma once

#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "core/Event.h"
#include "framework/Entity.h"

namespace gs {
class Scene;
}

namespace gs::editor {

struct EditorContext;

// 场景视图当前状态快照（SceneViewPanel 每帧写入）：World Space 画布创建摆位用。
//   center：视图中心（3D = 轨道目标/自由相机目标/场景相机前方；2D = 相机中心世界坐标，z=0）
//   right/up/normal：3D 视图相机基向量（normal = 画布 +Z，即朝相机方向）；2D 为默认轴。
// 无头自测不依赖场景视图，直接构造本结构喂给 CreateCanvasEntity。
struct EditorSceneViewInfo {
    bool valid = false;
    bool view3D = false;
    glm::vec3 center{0.0f, 0.0f, 0.0f};
    glm::vec3 right{1.0f, 0.0f, 0.0f};
    glm::vec3 up{0.0f, 1.0f, 0.0f};
    glm::vec3 normal{0.0f, 0.0f, 1.0f};
};

// ---- 动作表（M4.2）----------------------------------------------------------
// 菜单栏 / 工具栏 / 快捷键三处共用同一份定义：动作名、快捷键、可用条件、执行体。
// 快捷键判定走 OnEvent（物理键 + 自跟踪的 Ctrl/Shift），菜单/工具栏直接调 IsActionEnabled / InvokeAction。
// 本表属 core 层：不含 imgui / SDL / GL。
enum class EditorActionId {
    NewScene,
    OpenScene,
    OpenWorld, // M16.5：打开世界模态框（assets/worlds/*/*.world）
    Save,
    SaveAs,
    CloseWorld, // M16.5：退出世界编辑模式并清空场景（同 world.close）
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
// R2.4：确保当前场景绑定组件模式 TerrainSystem（编辑器默认关流送：全 tile 驻留）。
void EnsureTerrainSystem(EditorContext& ctx);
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

// ---- 世界（M16.4）----
// 打开 .world 进入世界编辑模式：清空场景与编辑状态，WorldHost 流式挂载 cell
// （流送参数取 ctx.worldStreamConfig；成功后自动打开世界面板并回写钳制后的配置）；
// 之后保存（Ctrl+S / SaveScene / 文件→保存世界）走 WorldHost::Save（只重写脏 cell）。
bool OpenWorldEditor(EditorContext& ctx, const std::string& worldPath);
// 关闭世界编辑模式：销毁挂载实体并释放 WorldHost（场景清空）。
void CloseWorldEditor(EditorContext& ctx);
// 保存当前世界（脏 cell 回写；失败写 statusError 与 error）。
bool SaveWorld(EditorContext& ctx, std::string* error = nullptr);

// ---- 撤销 / 重做 ----
bool UndoAction(EditorContext& ctx);
bool RedoAction(EditorContext& ctx);

// ---- 实体（全部经撤销栈，返回新实体 id 的动作失败时返回空句柄）----
EntityId CreateEmptyEntity(EditorContext& ctx);
EntityId CreateSpriteEntity(EditorContext& ctx);

// R2.4：创建地形实体（资产 + 场景 Terrain 组件），走撤销栈并选中新实体。
// name 用作资产目录名 assets/terrains/<name>（已存在则失败，不覆盖）；宽/高为 tile 数
// （1..64），初始高度为平地填充米数。返回新实体 ID（失败为空并写 statusError）。
EntityId CreateTerrainEntity(EditorContext& ctx, const std::string& name, int tilesX, int tilesY,
                             float fillHeight = 0.0f);

// 3D 图元类型（M8.2）：经 Hierarchy「3D 对象」菜单触发，走撤销栈。
enum class MeshEntityKind {
    Box,   // 立方体（单位立方体 × size，默认 1×1×1）
    Plane, // 平面（XZ 平面，默认 2×2）
};
EntityId CreateMeshEntity(EditorContext& ctx, MeshEntityKind kind);
// M8.3：创建一台带 Camera 组件的相机实体（位于 (0, 2.5, 6) 看向原点，与兜底 3D 视角一致）。
EntityId CreateCameraEntity(EditorContext& ctx);
// 物理创建菜单（M9.8）：2D「静态物理矩形 / 掉落方块」与 3D「掉落立方体」。
// 每个对象自带可见渲染 + Rigidbody/Collider，整次创建一条撤销命令。
enum class Physics2DEntityKind {
    StaticRectangle, // 静态物理矩形（地面/平台）
    FallingBox,      // 掉落方块（动态刚体）
};
enum class Physics3DEntityKind {
    FallingCube, // 掉落立方体（动态刚体）
};
EntityId CreatePhysics2DEntity(EditorContext& ctx, Physics2DEntityKind kind);
EntityId CreatePhysics3DEntity(EditorContext& ctx, Physics3DEntityKind kind);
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

// 编辑器创建 UI 文本时引用的默认通用字体（相对 assets/）。
// 字体资源与 OFL 许可见 assets/fonts/gui/；引擎 gui 模块自身不硬编码任何资源路径。
inline constexpr const char* kDefaultUIFontPath = "fonts/gui/noto16.fnt";
// 编辑器创建滚动区时引用的默认中性九宫格面板（相对 assets/，来源见 assets/textures/gui/README.md）。
inline constexpr const char* kDefaultUIThemePanelPath = "textures/gui/panel9.png";

// 通用 UI 实体的创建类型（经 Hierarchy「UI」菜单触发，走撤销栈）。
enum class UIElementKind {
    Canvas,           // 画布根（Overlay）：UIRoot + 铺满的 UILayout
    CanvasWorldSpace, // 画布根（World Space）：按当前视图中心摆位并正对相机（3D）
    Image,       // 图片 / 纯色块
    Text,        // 文本（默认字体 kDefaultUIFontPath）
    Empty,       // 空 UI 节点（只带 UILayout，作为分组容器）
    Button,      // 按钮（UIButton）
    Toggle,      // 开关（UIToggle）
    ToggleGroup, // 开关互斥组容器（UIToggleGroup，子节点挂其下）
    Slider,      // 水平滑条（UISlider）
    StackLayout, // 横/纵向排布组（UIStackLayout）
    ScrollRect,  // 滚动裁剪区（UIScrollRect + 九宫格背景）
};

// E2.2：创建画布实体（Overlay / WorldSpace）。WorldSpace 置于当前视图中心、默认 worldScale；
// 3D 视图朝向与场景视图相机一致（画布 +Z 法线朝相机，1:1 正对），2D 视图 rot=0。
// 位置/旋转只写画布实体 Transform（唯一真相）。EditorActions::CreateUIElement 与无头自测共用。
gs::Entity& CreateCanvasEntity(gs::Scene& scene, bool worldSpace, const EditorSceneViewInfo& sceneView);

// 创建 UI 元素（返回新实体 id；播放态 / 失败返回空句柄）。
//   - 非 Canvas 元素会挂到 parentHint（若它是 UI 实体）下；否则找场景里最早的 UIRoot，
//     没有则先在同一个撤销事务里自动补建 Canvas；
//   - 整次操作（含自动补建的 Canvas）合并成一条 SceneStructureCommand，撤销一步还原。
EntityId CreateUIElement(EditorContext& ctx, UIElementKind kind, EntityId parentHint = EntityId{});

// ---- 播放 ----
bool PlayStart(EditorContext& ctx);
void PlayPause(EditorContext& ctx);
void PlayResume(EditorContext& ctx);
void PlayStep(EditorContext& ctx);
bool PlayStop(EditorContext& ctx);
// 释放播放期物理世界与系统（停止播放成功、编辑器关闭时调用；幂等）。
void TeardownPlayPhysics(EditorContext& ctx);
// 切换物理线框显示（M9.8：场景视图工具栏按钮与控制台 physics.toggle 共用）。
// 返回切换后的可见状态，并写日志「编辑器物理: 线框显示切换为 显示/隐藏」。
bool TogglePhysicsWireframe(EditorContext& ctx);

} // namespace gs::editor
