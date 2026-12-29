#pragma once

#include <optional>
#include <unordered_set>

#include "core/SlotMap.h"
#include "editor/core/EditorActions.h"
#include "framework/Entity.h"

namespace gs {
class Entity;
}

namespace gs::editor {

struct EditorContext;
struct TreeSnapshot;

// 层级面板（M3 可编辑；M4.3 打磨）：列出场景实体树（父子关系来自 Transform，排序按创建序 order）。
//   - 单击选中（写 ctx.selection）；active=false 的实体灰显；
//   - 顶部按钮「＋空实体 / ＋2D 对象 / ＋3D 对象 / ＋UI / 复制 / 删除」+ 搜索过滤框（名字子串，命中项自动展开祖先）；
//   - 右键菜单：重命名 / 复制 / 删除 / 设为根 / UI / 3D 对象；双击行内重命名（InputText，失焦或回车提交）；
//   - 拖拽改父（M4.3）：拖到实体上成为其子（保持世界位置、反成环）；拖到列表下方空白处成为根；
//     整次拖拽一条撤销命令；
//   - 所有改动都走 EditorActions（经撤销栈，播放期间禁用）。
//
// 注意：创建/删除/复制等结构操作一律**延后到本帧遍历结束后**执行——否则在递归画树
// 的过程中删掉实体（或录制到 snapshot 里的指针失效）会踩悬空引用。
class HierarchyPanel {
public:
    void Draw(EditorContext& ctx);

private:
    void DrawEntityNode(EditorContext& ctx, const TreeSnapshot& snapshot, gs::Entity& entity,
                        bool filterActive, const std::unordered_set<unsigned int>& visible);
    void ProcessPendingActions(EditorContext& ctx);
    void BeginRename(const gs::Entity& entity);
    void CommitRename(EditorContext& ctx, gs::Entity& entity);
    void CancelRename();

    // 行内重命名状态
    EntityId m_Renaming{};
    EntityId m_RenameActiveEntity{};
    bool m_FocusRename = false;
    bool m_RenameActive = false;
    char m_RenameBuffer[128] = {};

    // 搜索过滤（按名字子串，大小写不敏感 ASCII）
    char m_SearchBuffer[128] = {};

    // 延后执行的操作意图（树遍历结束后统一处理）
    int m_PendingCreate = 0; // 0=无 1=空实体 2=2D 精灵对象
    std::optional<Physics2DEntityKind> m_PendingCreatePhysics2D; // M9.8 2D 物理对象
    std::optional<Physics3DEntityKind> m_PendingCreatePhysics3D; // M9.8 3D 物理对象
    std::optional<MeshEntityKind> m_PendingCreateMesh; // 待创建 3D 图元类型；空 = 无
    bool m_PendingCreateCamera = false;                // 待创建相机实体（M8.3）
    std::optional<UIElementKind> m_PendingCreateUI; // 待创建 UI 类型；空 = 无
    EntityId m_PendingCreateUIParent{}; // 右键命中的 UI 父级；空 = 自动挂到 Canvas
    EntityId m_PendingDelete{};
    EntityId m_PendingDuplicate{};
    EntityId m_PendingDetach{};
    EntityId m_PendingRename{};
    EntityId m_PendingReparentChild{};
    EntityId m_PendingReparentParent{}; // 空句柄 = 设为根

    // R2.4：创建地形（宽/高 tile 数 + 初始高度参数弹窗）
    bool m_PendingCreateTerrain = false;
    bool m_OpenCreateTerrain = false;
    char m_TerrainName[64] = "terrain";
    int m_TerrainWidth = 4;
    int m_TerrainHeight = 4;
    float m_TerrainFillHeight = 0.0f;
};

} // namespace gs::editor
