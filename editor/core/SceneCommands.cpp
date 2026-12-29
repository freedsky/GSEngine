#include "editor/core/SceneCommands.h"

#include <string>
#include <utility>

#include "core/Log.h"
#include "editor/core/SceneTextureBinder.h"
#include "framework/Component.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/Terrain/Terrain.h"
#include "framework/Transform.h"
#include "framework/gui/UISystem.h"

namespace gs::editor {

u64 ResolveCommandUid(gs::Scene& scene, EntityId entity) {
    const gs::Entity* found = scene.Find(entity);
    return found != nullptr ? found->uid : 0;
}

// ---- TransformValues --------------------------------------------------------

TransformValues TransformValues::Capture(const gs::Transform& transform) {
    TransformValues values;
    values.position = transform.GetLocalPosition();
    values.euler = transform.GetLocalEuler();
    values.scale = transform.GetLocalScale();
    return values;
}

void TransformValues::ApplyTo(gs::Transform& transform) const {
    transform.SetLocalPosition(position);
    transform.SetLocalEuler(euler);
    transform.SetLocalScale(scale);
}

bool TransformValues::operator==(const TransformValues& other) const noexcept {
    return position.x == other.position.x && position.y == other.position.y &&
           position.z == other.position.z && euler.x == other.euler.x &&
           euler.y == other.euler.y && euler.z == other.euler.z &&
           scale.x == other.scale.x && scale.y == other.scale.y && scale.z == other.scale.z;
}

// ---- ComponentFieldCommand --------------------------------------------------

ComponentFieldCommand::ComponentFieldCommand(gs::Scene& scene, gs::ResourceManager* resources,
                                             EntityId entity, std::string typeName,
                                             nlohmann::json before, nlohmann::json after,
                                             std::string displayName)
    : m_Scene(&scene),
      m_Resources(resources),
      m_EntityUid(ResolveCommandUid(scene, entity)),
      m_TypeName(std::move(typeName)),
      m_Before(std::move(before)),
      m_After(std::move(after)),
      m_Name(std::move(displayName)) {}

void ComponentFieldCommand::Apply(const nlohmann::json& data) {
    if (m_Scene == nullptr) {
        return;
    }
    gs::Entity* entity = m_Scene->FindByUid(m_EntityUid);
    if (entity == nullptr) {
        GS_LOG_WARN("撤销/重做: 找不到实体（组件 '{}' 的字段命令已忽略）", m_TypeName);
        return;
    }
    for (const auto& component : entity->Components()) {
        if (component == nullptr || component->TypeName() != m_TypeName) {
            continue;
        }
        if (!component->FromJson(data)) {
            GS_LOG_WARN("撤销/重做: 组件 '{}' 的数据无法应用（已忽略）", m_TypeName);
            return;
        }
        // SpriteRenderer/UIImage/UIText 的纹理/字体指针以及 UIRoot 的默认主题纹理是
        // 运行时字段、不进 JSON：改完路径要立即回填，否则画面还显示旧资源。
        if (SceneTextureBinder::NeedsRebind(m_TypeName) && m_Resources != nullptr) {
            SceneTextureBinder::BindEntity(*entity, *m_Resources);
        }
        return;
    }
    GS_LOG_WARN("撤销/重做: 实体上已没有组件 '{}'（命令已忽略）", m_TypeName);
}

void ComponentFieldCommand::Undo() {
    Apply(m_Before);
}

void ComponentFieldCommand::Redo() {
    Apply(m_After);
}

// ---- SceneStructureCommand --------------------------------------------------

SceneStructureCommand::SceneStructureCommand(gs::Scene& scene, gs::ResourceManager* resources,
                                             std::string displayName, std::string beforeText,
                                             std::string afterText)
    : m_Scene(&scene),
      m_Resources(resources),
      m_Name(std::move(displayName)),
      m_Before(std::move(beforeText)),
      m_After(std::move(afterText)) {}

void SceneStructureCommand::Apply(const std::string& text) {
    if (m_Scene == nullptr) {
        m_LastApplyOk = false;
        return;
    }
    std::string error;
    if (!gs::SceneSerializer::LoadFromString(*m_Scene, text, &error)) {
        // LoadFromString 失败时保证 out 原样不动（SceneSerializer 的既有契约）。
        GS_LOG_ERROR("撤销/重做失败: 场景快照无法还原（{}），当前场景保持不变", error);
        m_LastApplyOk = false;
        return;
    }
    if (m_Resources != nullptr) {
        SceneTextureBinder::Bind(*m_Scene, *m_Resources);
    }
    // 整场景重载后实体 id 全部重排：UI 交互/布局运行时状态必须作废（下一帧由渲染端重注入视口）。
    gs::gui::UISystem::Reset();
    m_Scene->RefreshTransforms();
    m_LastApplyOk = true;
}

void SceneStructureCommand::Undo() {
    Apply(m_Before);
}

void SceneStructureCommand::Redo() {
    Apply(m_After);
}

// ---- EntityNameCommand ------------------------------------------------------

EntityNameCommand::EntityNameCommand(gs::Scene& scene, EntityId entity, std::string before,
                                     std::string after, std::string displayName)
    : m_Scene(&scene),
      m_EntityUid(ResolveCommandUid(scene, entity)),
      m_Before(std::move(before)),
      m_After(std::move(after)),
      m_Name(std::move(displayName)) {}

void EntityNameCommand::Apply(const std::string& name) {
    if (m_Scene == nullptr) {
        return;
    }
    if (gs::Entity* entity = m_Scene->FindByUid(m_EntityUid); entity != nullptr) {
        entity->name = name;
    }
}

void EntityNameCommand::Undo() {
    Apply(m_Before);
}

void EntityNameCommand::Redo() {
    Apply(m_After);
}

// ---- EntityActiveCommand ----------------------------------------------------

EntityActiveCommand::EntityActiveCommand(gs::Scene& scene, EntityId entity, bool before,
                                         bool after, std::string displayName)
    : m_Scene(&scene),
      m_EntityUid(ResolveCommandUid(scene, entity)),
      m_Before(before),
      m_After(after),
      m_Name(std::move(displayName)) {}

void EntityActiveCommand::Apply(bool active) {
    if (m_Scene == nullptr) {
        return;
    }
    if (gs::Entity* entity = m_Scene->FindByUid(m_EntityUid); entity != nullptr) {
        entity->active = active;
    }
}

void EntityActiveCommand::Undo() {
    Apply(m_Before);
}

void EntityActiveCommand::Redo() {
    Apply(m_After);
}

// ---- TransformCommand -------------------------------------------------------

TransformCommand::TransformCommand(gs::Scene& scene, EntityId entity, TransformValues before,
                                   TransformValues after, std::string displayName)
    : m_Scene(&scene),
      m_EntityUid(ResolveCommandUid(scene, entity)),
      m_Before(before),
      m_After(after),
      m_Name(std::move(displayName)) {}

void TransformCommand::Apply(const TransformValues& values) {
    if (m_Scene == nullptr) {
        return;
    }
    if (gs::Entity* entity = m_Scene->FindByUid(m_EntityUid); entity != nullptr) {
        values.ApplyTo(entity->transform);
    }
}

void TransformCommand::Undo() {
    Apply(m_Before);
}

void TransformCommand::Redo() {
    Apply(m_After);
}

// ---- TerrainMoveCommand -----------------------------------------------------

TerrainMoveCommand::TerrainMoveCommand(gs::Scene& scene, EntityId entity, CellCoord beforeOffset,
                                       CellCoord afterOffset, std::string displayName)
    : m_Scene(&scene),
      m_EntityUid(ResolveCommandUid(scene, entity)),
      m_Before(beforeOffset),
      m_After(afterOffset),
      m_Name(std::move(displayName)) {}

void TerrainMoveCommand::Apply(const CellCoord& offset) {
    if (m_Scene == nullptr) {
        return;
    }
    gs::Entity* entity = m_Scene->FindByUid(m_EntityUid);
    if (entity == nullptr) {
        return;
    }
    gs::Terrain* terrain = entity->Get<gs::Terrain>();
    if (terrain == nullptr) {
        return;
    }
    terrain->gridOffset = offset;
    entity->transform.SetLocalPosition(gs::TerrainPositionFromOffset(offset));
    entity->transform.SetLocalRotation(glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
    entity->transform.SetLocalScale(glm::vec3{1.0f, 1.0f, 1.0f});
    m_Scene->RefreshTransforms();
}

void TerrainMoveCommand::Undo() {
    Apply(m_Before);
}

void TerrainMoveCommand::Redo() {
    Apply(m_After);
}

} // namespace gs::editor
