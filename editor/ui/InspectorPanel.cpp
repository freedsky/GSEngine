#include "editor/ui/InspectorPanel.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "imgui.h"

#include "core/Log.h"
#include "editor/core/EditorActions.h"
#include "editor/core/EditorContext.h"
#include "editor/core/SceneTextureBinder.h"
#include "editor/ui/EditorLayout.h"
#include "editor/ui/PropertyRegistry.h"
#include "editor/ui/Widgets.h"
#include "framework/Component.h"
#include "scripting/IScriptHost.h"
#include "scripting/ScriptComponent.h"
#include "scripting/ScriptSystem.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/Terrain/Terrain.h"

namespace gs::editor {

// ---- 编辑会话兜底 -----------------------------------------------------------

void InspectorPanel::OnFieldCommitted() {
    m_FieldDeactivated = true;
}

void InspectorPanel::CancelTracking() {
    m_TrackComponent = false;
    m_FieldDeactivated = false;
    m_TrackEntity = EntityId{};
    m_TrackTypeName.clear();
    m_TrackTransform = false;
    m_TransformDeactivated = false;
    m_TrackTransformEntity = EntityId{};
    m_TrackTransformTerrain = false;
    m_TrackTransformBeforeOffset = CellCoord{};
    m_TrackTransformLastOffset = CellCoord{};
}

void InspectorPanel::FlushComponentTracking(EditorContext& ctx) {
    if (!m_TrackComponent) {
        return;
    }
    const EntityId entityId = m_TrackEntity;
    const std::string typeName = m_TrackTypeName;
    const nlohmann::json before = m_TrackBefore;
    const nlohmann::json after = m_TrackLastAfter;
    m_TrackComponent = false;
    m_FieldDeactivated = false;
    m_TrackEntity = EntityId{};
    m_TrackTypeName.clear();

    if (before == after || ctx.scene == nullptr) {
        return;
    }
    gs::Entity* entity = ctx.scene->Find(entityId);
    if (entity == nullptr) {
        return;
    }
    // 值早已由控件写进组件：只入栈登记（Undo/Redo 时按 before/after 快照 FromJson）。
    ctx.undo.Push(std::make_unique<ComponentFieldCommand>(*ctx.scene, &ctx.engine.resources,
                                                          entityId, typeName, before, after,
                                                          "修改 " + typeName));
    if (SceneTextureBinder::NeedsRebind(typeName)) {
        SceneTextureBinder::BindEntity(*entity, ctx.engine.resources);
    }
}

void InspectorPanel::FlushTransformTracking(EditorContext& ctx) {
    if (!m_TrackTransform) {
        return;
    }
    const EntityId entityId = m_TrackTransformEntity;
    const TransformValues before = m_TrackTransformBefore;
    const TransformValues after = m_TrackTransformLast;
    const bool terrain = m_TrackTransformTerrain;
    const CellCoord beforeOffset = m_TrackTransformBeforeOffset;
    const CellCoord lastOffset = m_TrackTransformLastOffset;
    m_TrackTransform = false;
    m_TransformDeactivated = false;
    m_TrackTransformEntity = EntityId{};
    m_TrackTransformTerrain = false;
    m_TrackTransformBeforeOffset = CellCoord{};
    m_TrackTransformLastOffset = CellCoord{};

    if (before == after || ctx.scene == nullptr || ctx.scene->Find(entityId) == nullptr) {
        return;
    }
    if (terrain) {
        if (beforeOffset != lastOffset) {
            // gridOffset 变化由 TerrainSystem::Update 的绑定扫描自动检测（重建 chunk），无需手动失效。
            ctx.undo.Push(std::make_unique<TerrainMoveCommand>(*ctx.scene, entityId, beforeOffset,
                                                               lastOffset, "移动地形"));
        }
        return;
    }
    ctx.undo.Push(std::make_unique<TransformCommand>(*ctx.scene, entityId, before, after));
}

// ---- 实体头 -----------------------------------------------------------------

void InspectorPanel::DrawEntityHeader(EditorContext& ctx, gs::Entity& entity, bool editable) {
    if (m_HeaderEntity != entity.id) {
        m_HeaderEntity = entity.id;
        m_NameActive = false;
    }
    if (!editable) {
        m_NameActive = false;
    }
    if (!m_NameActive) {
        std::snprintf(m_NameBuffer, sizeof(m_NameBuffer), "%s", entity.name.c_str());
    }

    if (!editable) {
        ImGui::BeginDisabled();
    }
    const bool enter = ImGui::InputText(
        "名称", m_NameBuffer, sizeof(m_NameBuffer),
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    const bool active = ImGui::IsItemActive();
    const bool deactivated = ImGui::IsItemDeactivated();
    const bool deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
    if (editable) {
        m_NameActive = active;
        if (enter || (deactivated && deactivatedAfterEdit)) {
            const std::string newName = m_NameBuffer;
            m_NameActive = false;
            if (newName != entity.name) {
                RenameEntity(ctx, entity.id, newName); // 动作层写回 + EntityNameCommand
            }
        }
    }
    if (!editable) {
        ImGui::EndDisabled();
    }

    // 标签：M3 只展示（改名/改标签走层级或后续里程碑）
    char tag[128] = {};
    std::snprintf(tag, sizeof(tag), "%s", entity.tag.c_str());
    ImGui::InputText("标签", tag, sizeof(tag), ImGuiInputTextFlags_ReadOnly);

    bool activeFlag = entity.active;
    if (!editable) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Checkbox("启用（active）", &activeFlag) && editable) {
        SetEntityActive(ctx, entity.id, activeFlag); // 动作层写回 + EntityActiveCommand
    }
    if (!editable) {
        ImGui::EndDisabled();
    }

    ImGui::TextDisabled("EntityId #%u（世代 %u） | 创建序 %llu", entity.id.index,
                        entity.id.generation, static_cast<unsigned long long>(entity.order));
}

// ---- Transform --------------------------------------------------------------

void InspectorPanel::DrawTransform(EditorContext& ctx, gs::Entity& entity, bool editable) {
    if (m_TrackTransform && m_TrackTransformEntity != entity.id) {
        FlushTransformTracking(ctx); // 选中切换：先把上一次编辑提交掉
    }

    gs::Transform& transform = entity.transform;
    gs::Terrain* terrainComp = entity.Get<gs::Terrain>();
    const bool isTerrain = terrainComp != nullptr;
    const CellCoord beforeOffset =
        isTerrain ? terrainComp->gridOffset : CellCoord{};
    ImGui::SeparatorText("Transform");

    const TransformValues pre = TransformValues::Capture(transform);
    m_TransformDeactivated = false;

    if (!editable) {
        ImGui::BeginDisabled();
    }

    float position[3] = {transform.GetLocalPosition().x, transform.GetLocalPosition().y,
                         transform.GetLocalPosition().z};
    if (widgets::DragFloat3Row("位置", position, 1.0f, 0.0f, 0.0f, "%.1f") && editable) {
        if (isTerrain) {
            // R2-H：地形只允许 16 m 网格平移 → gridOffset；Y 恒 0、旋转/缩放锁定。
            const CellCoord snapped =
                gs::TerrainOffsetFromPosition(glm::vec3{position[0], 0.0f, position[2]});
            terrainComp->gridOffset = snapped;
            const glm::vec3 snappedPos = gs::TerrainPositionFromOffset(snapped);
            transform.SetLocalPosition(snappedPos);
            transform.SetLocalRotation(glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
            transform.SetLocalScale(glm::vec3{1.0f, 1.0f, 1.0f});
        } else {
            transform.SetLocalPosition(glm::vec3{position[0], position[1], position[2]});
        }
    }
    if (editable && ImGui::IsItemDeactivatedAfterEdit()) {
        m_TransformDeactivated = true;
    }
    if (isTerrain) {
        ImGui::TextDisabled("地形位置吸附 16 m 网格；gridOffset (%d, %d)",
                            terrainComp->gridOffset.x, terrainComp->gridOffset.y);
    }

    // 旋转：内部存四元数（快照/撤销走欧拉角弧度），界面三轴按角度显示与输入
    // （全编辑器统一 rad 存储、deg 显示，转换只在这里做一次；M8.3）。
    if (isTerrain) {
        ImGui::BeginDisabled();
    }
    const glm::vec3 localEuler = transform.GetLocalEuler();
    float rotationDegrees[3] = {glm::degrees(localEuler.x), glm::degrees(localEuler.y),
                                glm::degrees(localEuler.z)};
    if (widgets::DragFloat3Row("旋转 (°)", rotationDegrees, 0.5f, 0.0f, 0.0f, "%.1f") &&
        editable) {
        transform.SetLocalEuler(glm::vec3{glm::radians(rotationDegrees[0]),
                                          glm::radians(rotationDegrees[1]),
                                          glm::radians(rotationDegrees[2])});
    }
    if (editable && ImGui::IsItemDeactivatedAfterEdit()) {
        m_TransformDeactivated = true;
    }

    // 缩放钳到 >= 0.01：0/负缩放会让父矩阵不可逆（子实体世界换算失真）。
    float scale[3] = {transform.GetLocalScale().x, transform.GetLocalScale().y,
                      transform.GetLocalScale().z};
    if (widgets::DragFloat3Row("缩放", scale, 0.01f, 0.01f, 0.0f, "%.3f") && editable) {
        transform.SetLocalScale(glm::vec3{scale[0], scale[1], scale[2]});
    }
    if (editable && ImGui::IsItemDeactivatedAfterEdit()) {
        m_TransformDeactivated = true;
    }
    if (isTerrain) {
        ImGui::EndDisabled();
        ImGui::TextDisabled("地形实体旋转/缩放已锁定（同 Unity）");
    }

    if (!editable) {
        ImGui::EndDisabled();
    }

    const TransformValues post = TransformValues::Capture(transform);
    const glm::vec3 world = transform.WorldPosition3D();
    ImGui::TextDisabled("世界坐标: (%.1f, %.1f, %.1f)", world.x, world.y, world.z);

    if (!editable) {
        m_TrackTransform = false; // 进入播放：放弃未提交的手势（值已写入，但不该再改场景）
        m_TransformDeactivated = false;
        return;
    }

    if (!m_TrackTransform) {
        if (post != pre) {
            m_TrackTransform = true;
            m_TrackTransformEntity = entity.id;
            m_TrackTransformBefore = pre;
            m_TrackTransformLast = post;
            m_TrackTransformTerrain = isTerrain;
            m_TrackTransformBeforeOffset = beforeOffset;
            m_TrackTransformLastOffset =
                isTerrain ? terrainComp->gridOffset : CellCoord{};
        }
        return; // 手势起始帧先不提交，等松手 / 下一帧兜底
    }
    if (m_TrackTransformEntity != entity.id) {
        return;
    }
    m_TrackTransformLast = post;
    if (isTerrain && m_TrackTransformTerrain) {
        m_TrackTransformLastOffset = terrainComp->gridOffset;
    }
    if (m_TransformDeactivated || !ImGui::IsAnyItemActive()) {
        if (m_TrackTransformBefore != m_TrackTransformLast) {
            if (m_TrackTransformTerrain) {
                if (m_TrackTransformBeforeOffset != m_TrackTransformLastOffset) {
                    // gridOffset 变化由 TerrainSystem::Update 自动检测并重建 chunk。
                    ctx.undo.Push(std::make_unique<TerrainMoveCommand>(
                        *ctx.scene, m_TrackTransformEntity, m_TrackTransformBeforeOffset,
                        m_TrackTransformLastOffset, "移动地形"));
                    GS_LOG_INFO("编辑器: 地形平移 '{}' gridOffset=({}, {})", entity.name,
                                m_TrackTransformLastOffset.x, m_TrackTransformLastOffset.y);
                }
            } else {
                ctx.undo.Push(std::make_unique<TransformCommand>(
                    *ctx.scene, m_TrackTransformEntity, m_TrackTransformBefore,
                    m_TrackTransformLast));
            }
        }
        m_TrackTransform = false;
        m_TransformDeactivated = false;
        m_TrackTransformEntity = EntityId{};
        m_TrackTransformTerrain = false;
        m_TrackTransformBeforeOffset = CellCoord{};
        m_TrackTransformLastOffset = CellCoord{};
    }
}

// ---- 脚本卡片（S4.4）--------------------------------------------------------

void InspectorPanel::DrawScriptJsonFallback(EditorContext& ctx, gs::ScriptComponent& scriptComponent) {
    if (m_ScriptFieldsComponent != &scriptComponent) {
        m_ScriptFieldsComponent = &scriptComponent;
        m_ScriptFieldsBuffer = scriptComponent.Fields().dump(2);
        m_ScriptFieldsEditing = false;
    }
    if (!m_ScriptFieldsEditing) {
        const std::string current = scriptComponent.Fields().dump(2);
        if (current != m_ScriptFieldsBuffer) {
            m_ScriptFieldsBuffer = current;
        }
    }
    char buffer[4096] = {};
    const std::size_t copyLength =
        std::min(m_ScriptFieldsBuffer.size(), sizeof(buffer) - 1);
    std::memcpy(buffer, m_ScriptFieldsBuffer.data(), copyLength);
    buffer[copyLength] = '\0';
    bool invalid = false;
    if (ImGui::InputTextMultiline("##script_fields_json", buffer, sizeof(buffer),
                                  ImVec2(-1.0f, 120.0f))) {
        m_ScriptFieldsBuffer = buffer;
        try {
            nlohmann::json parsed = nlohmann::json::parse(m_ScriptFieldsBuffer);
            if (parsed.is_object()) {
                scriptComponent.SetFields(parsed);
                // Play 中：同步写入运行实例（实时生效；停止后由快照回滚）。
                if (!ctx.IsEditable()) {
                    auto* host = gs::ScriptSystem::Instance().Host();
                    if (host != nullptr && scriptComponent.InstanceHandle() != 0) {
                        (void)host->SetFields(scriptComponent.InstanceHandle(),
                                              parsed.dump());
                    }
                }
            } else {
                invalid = true;
            }
        } catch (const std::exception&) {
            invalid = true;
        }
    }
    m_ScriptFieldsEditing = ImGui::IsItemActive();
    if (invalid) {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "字段 JSON 无效（需为对象）");
    }
}

void InspectorPanel::DrawScriptCard(EditorContext& ctx, gs::ScriptComponent& scriptComponent) {
    auto* host = gs::ScriptSystem::Instance().Host();
    const std::string scriptName = scriptComponent.ScriptName();
    const ImVec4 warnColor(1.0f, 0.4f, 0.4f, 1.0f);
    const bool runtimePlay = !ctx.IsEditable();

    bool unknownClass = false;
    if (host != nullptr && !scriptName.empty()) {
        const std::vector<std::string> types = host->ScanTypes();
        unknownClass = std::find(types.begin(), types.end(), scriptName) == types.end();
    }
    if (gs::ScriptComponent::IsScriptRejected(scriptName)) {
        ImGui::TextColored(warnColor, "脚本类名与内置组件类型冲突，已拒绝加载（字段数据保留）");
    } else if (unknownClass) {
        ImGui::TextColored(warnColor, "脚本类 '%s' 未找到（可能已删除/改名），字段数据已保留",
                           scriptName.c_str());
    } else if (runtimePlay && scriptComponent.ClassMissing()) {
        ImGui::TextColored(warnColor, "脚本实例创建失败（详见日志），字段数据已保留");
    }

    if (runtimePlay) {
        ImGui::TextDisabled("播放中：修改实时生效，停止播放后回滚");
    }

    if (host == nullptr || scriptName.empty()) {
        DrawScriptJsonFallback(ctx, scriptComponent);
        return;
    }
    const std::vector<gs::ScriptFieldInfo> schema = host->GetFieldSchema(scriptName);
    if (schema.empty()) {
        DrawScriptJsonFallback(ctx, scriptComponent);
        return;
    }

    // Play 中展示运行实例的实时值；编辑态用 C++ 字段块。
    nlohmann::json fields = scriptComponent.Fields();
    if (runtimePlay && scriptComponent.InstanceHandle() != 0) {
        try {
            nlohmann::json live =
                nlohmann::json::parse(host->ExportJson(scriptComponent.InstanceHandle()));
            if (live.is_object()) {
                fields = std::move(live);
            }
        } catch (const std::exception&) {
        }
    }
    if (!fields.is_object()) {
        fields = nlohmann::json::object();
    }
    bool changed = false;
    ImGui::PushID("script_card");
    for (const gs::ScriptFieldInfo& info : schema) {
        ImGui::PushID(info.name.c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(info.name.c_str());
        ImGui::SameLine(160.0f);
        ImGui::SetNextItemWidth(-1.0f);
        const auto it = fields.find(info.name);
        const bool has = it != fields.end();
        if (info.type == "int") {
            int value = (has && it->is_number_integer()) ? it->get<int>() : 0;
            const int lo = std::min(-1000, value < 0 ? value * 2 : -1000);
            const int hi = std::max(1000, value > 0 ? value * 2 : 1000);
            if (ImGui::SliderInt("##value", &value, lo, hi)) {
                fields[info.name] = value;
                changed = true;
            }
            if (!runtimePlay && ImGui::IsItemDeactivatedAfterEdit()) {
                OnFieldCommitted();
            }
        } else if (info.type == "float") {
            float value = (has && it->is_number()) ? it->get<float>() : 0.0f;
            const float lo = std::min(-100.0f, value < 0.0f ? value * 2.0f : -100.0f);
            const float hi = std::max(100.0f, value > 0.0f ? value * 2.0f : 100.0f);
            if (ImGui::SliderFloat("##value", &value, lo, hi)) {
                fields[info.name] = value;
                changed = true;
            }
            if (!runtimePlay && ImGui::IsItemDeactivatedAfterEdit()) {
                OnFieldCommitted();
            }
        } else if (info.type == "bool") {
            bool value = has && it->is_boolean() ? it->get<bool>() : false;
            if (ImGui::Checkbox("##value", &value)) {
                fields[info.name] = value;
                changed = true;
                if (!runtimePlay) {
                    OnFieldCommitted();
                }
            }
        } else if (info.type == "string") {
            char buffer[256] = {};
            if (has && it->is_string()) {
                const std::string text = it->get<std::string>();
                const std::size_t length = std::min(text.size(), sizeof(buffer) - 1);
                std::memcpy(buffer, text.data(), length);
                buffer[length] = '\0';
            }
            if (ImGui::InputText("##value", buffer, sizeof(buffer))) {
                fields[info.name] = std::string(buffer);
                changed = true;
            }
            if (!runtimePlay && ImGui::IsItemDeactivatedAfterEdit()) {
                OnFieldCommitted();
            }
        } else if (info.type == "enum") {
            const int current = (has && it->is_number_integer()) ? it->get<int>() : 0;
            int index = 0;
            for (std::size_t i = 0; i < info.enumValues.size(); ++i) {
                if (info.enumValues[i] == current) {
                    index = static_cast<int>(i);
                    break;
                }
            }
            std::vector<const char*> names;
            names.reserve(info.enumNames.size());
            for (const std::string& name : info.enumNames) {
                names.push_back(name.c_str());
            }
            const char* preview = (!names.empty() && index >= 0 &&
                                   index < static_cast<int>(names.size()))
                                      ? names[static_cast<std::size_t>(index)]
                                      : "?";
            if (!names.empty() && ImGui::BeginCombo("##value", preview)) {
                for (int i = 0; i < static_cast<int>(names.size()); ++i) {
                    const bool selected = i == index;
                    if (ImGui::Selectable(names[static_cast<std::size_t>(i)], selected)) {
                        if (i < static_cast<int>(info.enumValues.size())) {
                            fields[info.name] = info.enumValues[static_cast<std::size_t>(i)];
                            changed = true;
                            if (!runtimePlay) {
                                OnFieldCommitted();
                            }
                        }
                    }
                    if (selected) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            } else if (names.empty()) {
                ImGui::TextDisabled("%d", current);
            }
        } else {
            // 数组 / Script 引用等：只读展示（数组可在「高级 JSON」里编辑）。
            const std::string text = has ? it->dump() : "null";
            ImGui::TextDisabled("%s", text.c_str());
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    if (changed) {
        scriptComponent.SetFields(fields);
        if (runtimePlay && scriptComponent.InstanceHandle() != 0) {
            // 实时回填运行实例（若本帧宿主尚未创建实例则下一帧创建时用字段块）。
            (void)host->SetFields(scriptComponent.InstanceHandle(), fields.dump());
        }
    }
    if (ImGui::TreeNode("高级 JSON（直接编辑）")) {
        DrawScriptJsonFallback(ctx, scriptComponent);
        ImGui::TreePop();
    }
}

// ---- 组件 -------------------------------------------------------------------

void InspectorPanel::DrawComponents(EditorContext& ctx, gs::Entity& entity, bool editable) {
    if (m_TrackComponent && m_TrackEntity != entity.id) {
        FlushComponentTracking(ctx);
    }

    ImGui::SeparatorText("组件");
    const auto& components = entity.Components();
    if (components.empty()) {
        ImGui::TextDisabled("（没有组件）");
    }

    PropertyDrawContext drawContext;
    drawContext.edit = editable ? this : nullptr;
    drawContext.pickedAsset = &ctx.projectSelection;
    drawContext.entity = entity.id;
    drawContext.transform = &entity.transform;
    drawContext.scene = ctx.scene;
    drawContext.selectedEntity = ctx.selection.Primary();

    int index = 0;
    for (const auto& componentPtr : components) {
        gs::Component& component = *componentPtr;
        const std::string typeName{component.TypeName()};

        // 注意：不在这里按"类型不同"做 Flush——拖一个组件时后面的组件每帧都会经过这里，
        // 会把同一次拖拽拆成多条撤销。正在跟踪的组件在它自己的绘制分支里按"松手/停用"提交；
        // 这里只处理"实体换了"（选中被外部改动等兜底）。
        if (m_TrackComponent && m_TrackEntity != entity.id) {
            FlushComponentTracking(ctx);
        }

        ImGui::PushID(index++);
        const bool open = ImGui::CollapsingHeader(
            typeName.c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);

        // 标题行右侧「移除」按钮：只记录意图，遍历结束后统一执行。
        if (editable && PropertyRegistry::Get().HasRemover(typeName)) {
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 48.0f);
            if (ImGui::SmallButton("移除")) {
                m_PendingRemoveType = typeName;
            }
        }

        if (open) {
            if (editable) {
                // 注意：ToJson 是往传入的 json 上**追加**字段，不负责清空——
                // 复用成员必须每帧重置为对象，否则会残留上一个组件的字段（假编辑）。
                m_PreFrameJson = nlohmann::json::object();
                component.ToJson(m_PreFrameJson);
                m_FieldDeactivated = false;

                if (!PropertyRegistry::Get().Draw(component, PropertyMode::Edit, drawContext)) {
                    if (auto* scriptComponent = dynamic_cast<gs::ScriptComponent*>(&component)) {
                        DrawScriptCard(ctx, *scriptComponent);
                    } else {
                        // 未注册绘制器：组件自己的 JSON 只读兜底（字段再多也不丢信息）。
                        nlohmann::json json;
                        component.ToJson(json);
                        const std::string text = json.dump(2);
                        ImGui::TextUnformatted(text.c_str());
                    }
                }

                // ---- 组件字段编辑会话：差异检测 + 停用提交 ----
                nlohmann::json post;
                component.ToJson(post);
                if (!m_TrackComponent) {
                    if (post != m_PreFrameJson) {
                        m_TrackComponent = true;
                        m_TrackEntity = entity.id;
                        m_TrackTypeName = typeName;
                        m_TrackBefore = m_PreFrameJson;
                        m_TrackLastAfter = post;
                    }
                } else if (m_TrackEntity == entity.id && m_TrackTypeName == typeName) {
                    m_TrackLastAfter = post;
                    if (m_FieldDeactivated || !ImGui::IsAnyItemActive()) {
                        if (m_TrackBefore != m_TrackLastAfter) {
                            ctx.undo.Push(std::make_unique<ComponentFieldCommand>(
                                *ctx.scene, &ctx.engine.resources, m_TrackEntity,
                                m_TrackTypeName, m_TrackBefore, m_TrackLastAfter,
                                "修改 " + m_TrackTypeName));
                            if (SceneTextureBinder::NeedsRebind(m_TrackTypeName)) {
                                // texturePath / fontPath / defaultTexture 可能刚改：立刻回填资源指针。
                                SceneTextureBinder::BindEntity(entity, ctx.engine.resources);
                            }
                        }
                        m_TrackComponent = false;
                        m_FieldDeactivated = false;
                        m_TrackEntity = EntityId{};
                        m_TrackTypeName.clear();
                    }
                }
            } else {
                if (!PropertyRegistry::Get().Draw(component, PropertyMode::ReadOnly, drawContext)) {
                    if (auto* scriptComponent = dynamic_cast<gs::ScriptComponent*>(&component)) {
                        // 脚本卡片在 Play 中仍可编辑（实时回填运行实例；其余组件保持只读）。
                        DrawScriptCard(ctx, *scriptComponent);
                    } else {
                        nlohmann::json json;
                        component.ToJson(json);
                        const std::string text = json.dump(2);
                        ImGui::TextUnformatted(text.c_str());
                    }
                }
            }
        }
        ImGui::PopID();
    }

    // ---- 添加组件（弹窗列出注册表，过滤已有类型）----
    ImGui::Spacing();
    ImGui::BeginDisabled(!editable);
    if (ImGui::Button("添加组件")) {
        ImGui::OpenPopup("##add_component_popup");
    }
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("##add_component_popup")) {
        const std::vector<std::string> typeNames = gs::SceneSerializer::ComponentTypeNames();
        const std::vector<std::string> scriptNames = gs::ScriptComponent::RegisteredScriptNames();
        bool any = false;
        // 内置/普通组件（跳过裸桥占位 "ScriptComponent"，脚本类在下方「脚本」分组）。
        for (const std::string& typeName : typeNames) {
            if (typeName == "ScriptComponent" || entity.Has(typeName) ||
                std::find(scriptNames.begin(), scriptNames.end(), typeName) !=
                    scriptNames.end()) {
                continue;
            }
            any = true;
            if (ImGui::MenuItem(typeName.c_str())) {
                m_PendingAddType = typeName;
            }
        }
        if (!scriptNames.empty()) {
            ImGui::SeparatorText("脚本");
            for (const std::string& scriptName : scriptNames) {
                if (entity.Has(scriptName)) {
                    continue;
                }
                any = true;
                if (ImGui::MenuItem(scriptName.c_str())) {
                    m_PendingAddType = scriptName;
                }
            }
        }
        if (!any) {
            ImGui::TextDisabled("（所有已注册组件都已添加）");
        }
        ImGui::EndPopup();
    }

    // ---- 延后的组件增删（此时已离开 Components() 遍历）----
    if (!m_PendingRemoveType.empty()) {
        const std::string typeName = m_PendingRemoveType;
        m_PendingRemoveType.clear();
        if (editable) {
            if (m_TrackComponent && m_TrackEntity == entity.id && m_TrackTypeName == typeName) {
                FlushComponentTracking(ctx); // 先提交该组件上未落栈的字段编辑
            }
            const std::string before = gs::SceneSerializer::SaveToString(*ctx.scene, true);
            if (PropertyRegistry::Get().RemoveComponent(entity, typeName)) {
                const std::string after = gs::SceneSerializer::SaveToString(*ctx.scene, true);
                ctx.undo.Push(std::make_unique<SceneStructureCommand>(
                    *ctx.scene, &ctx.engine.resources, "移除组件 " + typeName, before, after));
                GS_LOG_INFO("编辑器: 实体 '{}' 移除组件 {}", entity.name, typeName);
            } else {
                GS_LOG_WARN("编辑器: 无法移除组件 '{}'（未注册移除桥）", typeName);
            }
        }
    }

    if (!m_PendingAddType.empty()) {
        const std::string typeName = m_PendingAddType;
        m_PendingAddType.clear();
        if (editable) {
            const std::string before = gs::SceneSerializer::SaveToString(*ctx.scene, true);
            std::unique_ptr<gs::Component> component =
                gs::SceneSerializer::CreateComponent(typeName);
            if (component != nullptr) {
                entity.Add(std::move(component)); // OnAttach 由 Add 负责
                if (SceneTextureBinder::NeedsRebind(typeName)) {
                    // 新挂的 MeshRenderer/带资源组件立刻回填网格/纹理指针，避免首帧不显示。
                    SceneTextureBinder::BindEntity(entity, ctx.engine.resources);
                }
                const std::string after = gs::SceneSerializer::SaveToString(*ctx.scene, true);
                ctx.undo.Push(std::make_unique<SceneStructureCommand>(
                    *ctx.scene, &ctx.engine.resources, "添加组件 " + typeName, before, after));
                GS_LOG_INFO("编辑器: 实体 '{}' 添加组件 {}", entity.name, typeName);
            } else {
                GS_LOG_WARN("编辑器: 无法创建组件 '{}'（未注册）", typeName);
            }
        }
    }
}

// ---- 面板入口 ---------------------------------------------------------------

void InspectorPanel::Draw(EditorContext& ctx) {
    if (!ctx.showInspector) {
        return; // 面板隐藏（视图菜单/右上角关闭）：不提交窗口，停靠页随之隐藏
    }
    if (!ImGui::Begin(kInspectorWindow, &ctx.showInspector, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    const bool editable = ctx.IsEditable();
    if (!editable) {
        // 进入播放：未提交的手势先落栈（值已写入的不能丢），之后整块只读。
        FlushComponentTracking(ctx);
        FlushTransformTracking(ctx);
    }

    gs::Entity* entity =
        (ctx.scene != nullptr) ? ctx.scene->Find(ctx.selection.Primary()) : nullptr;
    if (entity == nullptr) {
        // 选中被清空 / 实体被删：把旧手势提交掉（实体还在就入栈）。
        FlushComponentTracking(ctx);
        FlushTransformTracking(ctx);
        ImGui::TextDisabled("未选中实体");
        ImGui::Spacing();
        ImGui::TextWrapped("在「层级」面板或场景视图中点击一个实体，这里会显示并编辑它的 "
                           "Transform 与组件（可编辑并支持撤销；播放期间只读）。");
        ImGui::End();
        return;
    }

    ImGui::PushID(static_cast<int>(entity->id.index));
    DrawEntityHeader(ctx, *entity, editable);
    DrawTransform(ctx, *entity, editable);
    DrawComponents(ctx, *entity, editable);
    ImGui::PopID();

    ImGui::End();
}

} // namespace gs::editor
