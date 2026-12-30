#pragma once

#include <string>

#include <nlohmann/json.hpp>

#include "core/SlotMap.h"
#include "framework/Entity.h"
#include "editor/core/SceneCommands.h"
#include "editor/ui/PropertyRegistry.h"

namespace gs {
class Entity;
class ScriptComponent;
}

namespace gs::editor {

struct EditorContext;

// 属性检查器（M3 可编辑）：
//   - 实体头：名称 InputText（回车 / 失焦提交 EntityNameCommand）、启用 Checkbox（EntityActiveCommand）；
//   - Transform：位置 / 旋转(角度) / 缩放，一次拖拽提交一条 TransformCommand；
//   - 组件：PropertyRegistry::Draw(Edit) 字段即改即预览（场景视图即时反映），控件停用后提交
//     一条 ComponentFieldCommand（整组件 JSON before/after 快照，一套顶所有组件）；
//   - 「添加组件」弹窗（过滤已有类型）与每个组件标题右侧「移除」按钮，都走结构快照命令；
//     增删意图延后到遍历 Components() 结束之后执行（不在循环里 erase）。
//   - 播放期间（IsEditable()==false）整块切到 PropertyMode::ReadOnly。
//
// 本类同时是 PropertyRegistry 的编辑会话（PropertyEditSession）：
//   「逐帧 JSON/Transform 差异」判定手势开始（记 before），
//   「控件停用事件（TrackEdit）+ 无激活控件兜底」判定手势结束（入栈一条命令）。
//   所以拖动中只改组件、不入栈 → 一次拖拽天然 = 一条撤销记录。
class InspectorPanel final : public PropertyEditSession {
public:
    void Draw(EditorContext& ctx);

    // PropertyEditSession：某个字段控件编辑结束（松手 / 失焦 / 复选点击完成）。
    void OnFieldCommitted() override;

private:
    void DrawEntityHeader(EditorContext& ctx, gs::Entity& entity, bool editable);
    void DrawTransform(EditorContext& ctx, gs::Entity& entity, bool editable);
    void DrawComponents(EditorContext& ctx, gs::Entity& entity, bool editable);
    // S4.4：脚本卡片（[SerializeField] 元数据驱动字段行；Play 中展示实例实时值并允许修改，
    // 修改实时回填运行实例，停止播放后由快照回滚）。
    void DrawScriptCard(EditorContext& ctx, gs::ScriptComponent& scriptComponent);
    void DrawScriptJsonFallback(EditorContext& ctx, gs::ScriptComponent& scriptComponent);

    void FlushComponentTracking(EditorContext& ctx);
    void FlushTransformTracking(EditorContext& ctx);
    void CancelTracking();

    // ---- 组件字段编辑手势 ----
    bool m_FieldDeactivated = false; // OnFieldCommitted 置位（一帧内有效）
    bool m_TrackComponent = false;
    EntityId m_TrackEntity{};
    std::string m_TrackTypeName;
    nlohmann::json m_TrackBefore;
    nlohmann::json m_TrackLastAfter;
    nlohmann::json m_PreFrameJson; // 当前帧绘制前的组件快照（检测"本帧是否被改"）

    // ---- Transform 编辑手势 ----
    bool m_TrackTransform = false;
    bool m_TransformDeactivated = false;
    EntityId m_TrackTransformEntity{};
    TransformValues m_TrackTransformBefore;
    TransformValues m_TrackTransformLast;
    // R2-H：地形实体位置编辑走 TerrainMoveCommand（gridOffset），旋转/缩放锁定。
    bool m_TrackTransformTerrain = false;
    CellCoord m_TrackTransformBeforeOffset{};
    CellCoord m_TrackTransformLastOffset{};

    // ---- 实体头输入缓冲 ----
    EntityId m_HeaderEntity{};
    char m_NameBuffer[128] = {};
    bool m_NameActive = false;

    // ---- 延后执行的组件意图（遍历 Components() 期间不增删）----
    std::string m_PendingAddType;
    std::string m_PendingRemoveType;

    // ---- S3 脚本字段 JSON 编辑缓冲（最小可用；S4 换成逐字段抽屉）----
    std::string m_ScriptFieldsBuffer;
    EntityId m_ScriptFieldsEntity{};
    const gs::Component* m_ScriptFieldsComponent = nullptr;
    bool m_ScriptFieldsEditing = false;
};

} // namespace gs::editor
