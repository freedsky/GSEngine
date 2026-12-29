#pragma once

#include <string>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "core/SlotMap.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Entity.h"
#include "editor/core/UndoStack.h"

namespace gs {
class ResourceManager;
class Scene;
class Transform;
}

namespace gs::editor {

// ---- TransformValues --------------------------------------------------------
// Transform 的前后值快照（pos 3 + euler 3 + scale 3 个 float，M8.3 旋转升维）。
// Transform 不是组件、没有 ToJson，所以单独一个值类型给 TransformCommand 用。
// 旋转以欧拉角（弧度：x=pitch / y=yaw / z=roll）快照，与 Transform::Get/SetLocalEuler
// 同一口径；纯 z 旋转时 x/y 恒为 0（与旧「绕 z 单角」逐值等价）。
struct TransformValues {
    glm::vec3 position{0.0f, 0.0f, 0.0f};
    glm::vec3 euler{0.0f, 0.0f, 0.0f}; // 弧度（与 Transform 内部 quat 同口径）
    glm::vec3 scale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] static TransformValues Capture(const gs::Transform& transform);
    void ApplyTo(gs::Transform& transform) const;

    [[nodiscard]] bool operator==(const TransformValues& other) const noexcept;
    [[nodiscard]] bool operator!=(const TransformValues& other) const noexcept {
        return !(*this == other);
    }
};

// ---- ComponentFieldCommand --------------------------------------------------
// 字段级通用命令（最常用，一套顶所有组件）：
//   数据 = EntityId + 组件类型名 + before/after 两份组件 ToJson 的整对象快照。
//   Undo/Redo 只是"按类型名找到组件 → FromJson(before/after)"。
//   不新增任何组件专属撤销代码：将来新组件只要实现了 ToJson/FromJson 就自动可撤销。
//
// 用法（Inspector）：控件编辑开始前的组件快照作 before，编辑结束后作 after；
// 值已由控件写进组件，所以走 UndoStack::Push（不是 Execute）。
class ComponentFieldCommand final : public Command {
public:
    ComponentFieldCommand(gs::Scene& scene, gs::ResourceManager* resources, EntityId entity,
                          std::string typeName, nlohmann::json before, nlohmann::json after,
                          std::string displayName);

    void Undo() override;
    void Redo() override;
    [[nodiscard]] const char* Name() const override { return m_Name.c_str(); }

private:
    void Apply(const nlohmann::json& data);

    gs::Scene* m_Scene = nullptr;
    gs::ResourceManager* m_Resources = nullptr; // 可空（无窗口单测）：跳过纹理回填
    // 存运行时身份 uid（不是 EntityId）：结构命令整场景快照重载后实体句柄会重排，
    // 但快照里的 "_uid" 会还原 uid，撤销/重做仍能找回同一实体（M15.3 验收修复）。
    u64 m_EntityUid = 0;
    std::string m_TypeName;
    nlohmann::json m_Before;
    nlohmann::json m_After;
    std::string m_Name;
};

// ---- SceneStructureCommand --------------------------------------------------
// 结构级快照命令：操作前后各一份 SceneSerializer::SaveToString(scene) 全文。
// 适用：创建 / 删除 / 复制实体、设为根、组件增删等一切结构变化。
//   Undo = LoadFromString(before) + 纹理回填 + RefreshTransforms；
//   Redo = LoadFromString(after) 同理。
// 取舍：O(场景大小) 文本序列化（基础版几十~几百实体无感），换来 100% 不漏字段
// （组件专有字段、父子关系、实体顺序）且不依赖任何 Clone() 新接口。
// EntityId 在整场重载后全部重排，但快照带 "_uid" 字段还原 Entity::uid：其余命令存的是
// uid（ResolveCommandUid），所以结构撤销/重做后仍能定位同一实体、可继续撤销更早的历史。
// 选中集仍只存 EntityId（会失效）—— 调用方需 Prune/Clear 选中（EditorActions 负责）。
class SceneStructureCommand final : public Command {
public:
    SceneStructureCommand(gs::Scene& scene, gs::ResourceManager* resources,
                          std::string displayName, std::string beforeText,
                          std::string afterText);

    void Undo() override;
    void Redo() override;
    [[nodiscard]] const char* Name() const override { return m_Name.c_str(); }
    // 整场文本重载：实体 id 全部重排、chunk 内部实体不在文本里，必须重建运行态。
    [[nodiscard]] bool NeedsSceneRebuild() const noexcept override { return true; }

    // 最近一次 Undo/Redo 的应用是否成功（文本解析失败时为 false，场景保持原样）。
    [[nodiscard]] bool LastApplySucceeded() const noexcept { return m_LastApplyOk; }

private:
    void Apply(const std::string& text);

    gs::Scene* m_Scene = nullptr;
    gs::ResourceManager* m_Resources = nullptr;
    std::string m_Name;
    std::string m_Before;
    std::string m_After;
    bool m_LastApplyOk = true;
};

// ---- EntityNameCommand ------------------------------------------------------
// 实体改名（保留 EntityId，不需要整场景重载）。
class EntityNameCommand final : public Command {
public:
    EntityNameCommand(gs::Scene& scene, EntityId entity, std::string before, std::string after,
                      std::string displayName = "重命名实体");

    void Undo() override;
    void Redo() override;
    [[nodiscard]] const char* Name() const override { return m_Name.c_str(); }

private:
    void Apply(const std::string& name);

    gs::Scene* m_Scene = nullptr;
    u64 m_EntityUid = 0;
    std::string m_Before;
    std::string m_After;
    std::string m_Name;
};

// ---- EntityActiveCommand ----------------------------------------------------
// 启用 / 禁用（active）切换。
class EntityActiveCommand final : public Command {
public:
    EntityActiveCommand(gs::Scene& scene, EntityId entity, bool before, bool after,
                        std::string displayName = "切换启用状态");

    void Undo() override;
    void Redo() override;
    [[nodiscard]] const char* Name() const override { return m_Name.c_str(); }

    [[nodiscard]] bool After() const noexcept { return m_After; }

private:
    void Apply(bool active);

    gs::Scene* m_Scene = nullptr;
    u64 m_EntityUid = 0;
    bool m_Before = true;
    bool m_After = true;
    std::string m_Name;
};

// ---- TransformCommand -------------------------------------------------------
// Transform 字段命令（Inspector 拖 Transform / 场景视图拖动实体）：
// 一次拖拽 = 一条命令（控件停用或鼠标释放时提交）。
class TransformCommand final : public Command {
public:
    TransformCommand(gs::Scene& scene, EntityId entity, TransformValues before,
                     TransformValues after,
                     std::string displayName = "修改 Transform");

    void Undo() override;
    void Redo() override;
    [[nodiscard]] const char* Name() const override { return m_Name.c_str(); }

private:
    void Apply(const TransformValues& values);

    gs::Scene* m_Scene = nullptr;
    u64 m_EntityUid = 0;
    TransformValues m_Before;
    TransformValues m_After;
    std::string m_Name;
};

// ---- TerrainMoveCommand -----------------------------------------------------
// R2.4/R2-H 地形平移命令：Transform position 同步 = TerrainPositionFromOffset(offset)
// （吸附 16 m 网格、Y=0、旋转/缩放恒等），组件 gridOffset 为平移真相；
// 撤销/重做只改实体与组件，chunk 重建由 TerrainSystem 下一帧按 offset 变化自动完成。
class TerrainMoveCommand final : public Command {
public:
    TerrainMoveCommand(gs::Scene& scene, EntityId entity, CellCoord beforeOffset,
                       CellCoord afterOffset, std::string displayName = "移动地形");

    void Undo() override;
    void Redo() override;
    [[nodiscard]] const char* Name() const override { return m_Name.c_str(); }

private:
    void Apply(const CellCoord& offset);

    gs::Scene* m_Scene = nullptr;
    u64 m_EntityUid = 0;
    CellCoord m_Before{};
    CellCoord m_After{};
    std::string m_Name;
};

// 构造函数里把 EntityId 解析成 Entity::uid 的小助手（定义在 SceneCommands.cpp；
// 找不到实体时返回 0，命令退化为空操作）。
[[nodiscard]] u64 ResolveCommandUid(gs::Scene& scene, EntityId entity);

} // namespace gs::editor
