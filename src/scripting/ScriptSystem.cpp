#include "scripting/ScriptSystem.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "framework/Scene.h"
#include "scripting/ComponentAccess.h"
#include "scripting/ScriptComponent.h"

namespace gs {

ScriptSystem& ScriptSystem::Instance() {
    static ScriptSystem s_Instance;
    return s_Instance;
}

void ScriptSystem::SetHost(IScriptHost* host) {
    if (m_Host == host) {
        return;
    }
    ResetSceneState(); // 用旧宿主销毁已创建实例
    m_ReloadRequested = false;
    m_ReloadPath.clear();
    m_Host = host;
}

void ScriptSystem::RequestSetEnabled(EntityId id, bool enabled) {
    PendingRequest request;
    request.kind = PendingRequest::Kind::SetEnabled;
    request.entity = id;
    request.enabled = enabled;
    m_Pending.push_back(request);
}

void ScriptSystem::RequestSetActive(EntityId id, bool active) {
    PendingRequest request;
    request.kind = PendingRequest::Kind::SetActive;
    request.entity = id;
    request.enabled = active;
    m_Pending.push_back(request);
}

void ScriptSystem::RequestDestroy(EntityId id) {
    PendingRequest request;
    request.kind = PendingRequest::Kind::DestroyEntity;
    request.entity = id;
    m_Pending.push_back(request);
}

int ScriptSystem::ExecutionOrderFor(const std::string& scriptName) {
    if (m_Host == nullptr || scriptName.empty()) {
        return 0;
    }
    const auto found = m_ExecutionOrderCache.find(scriptName);
    if (found != m_ExecutionOrderCache.end()) {
        return found->second;
    }
    const int order = m_Host->GetExecutionOrder(scriptName);
    m_ExecutionOrderCache.emplace(scriptName, order);
    return order;
}

void ScriptSystem::OnSceneUpdate(Scene& scene, float deltaSeconds) {
    if (m_Host == nullptr) {
        return; // 未接线 = 不存在
    }
    if (m_BoundScene != &scene) {
        ResetSceneState();
        m_BoundScene = &scene;
    }
    ++m_SceneUpdateCount;
    m_LastDelta = deltaSeconds;
    m_ElapsedSeconds += static_cast<double>(deltaSeconds);

    // 活跃列表按组件结构代次惰性重建（不逐帧全量扫）。
    RefreshActiveList(scene);
    // 新实例：创建 + Awake + OnEnable。
    SyncInstances(scene);
    // 主批：Start 懒调 + Update（单次跨界，按执行序）。
    m_Host->Tick(deltaSeconds);
    // LateUpdate 批（同一执行序）。
    m_Host->LateUpdate(deltaSeconds);
    // 安全点结算：挂起请求（结算中产生的新请求归下一帧）+ 脚本 Enabled 切换。
    FlushPending(scene);
    // S4.5：热重载请求在同一安全点入口结算（播放不中断）。
    if (m_ReloadRequested) {
        ApplyPendingReload(scene);
    }
}

void ScriptSystem::FlushSnapshots(Scene& scene) {
    if (m_Host == nullptr) {
        return;
    }
    if (m_BoundScene != &scene) {
        return;
    }
    RefreshActiveList(scene);
    for (const ActiveEntry& entry : m_Active) {
        if (entry.handle == 0 || entry.component == nullptr) {
            continue;
        }
        const std::string jsonText = m_Host->ExportJson(entry.handle);
        try {
            nlohmann::json parsed = nlohmann::json::parse(jsonText);
            if (parsed.is_object()) {
                entry.component->SetFields(std::move(parsed));
            }
        } catch (const std::exception&) {
            GS_LOG_WARN("脚本: 导出字段 JSON 解析失败（实体 index={}）", entry.entity.index);
        }
    }
}

void ScriptSystem::OnComponentDetached(ScriptComponent& component) {
    const ScriptInstanceHandle handle = component.InstanceHandle();
    if (handle == 0) {
        return;
    }
    component.SetInstanceHandle(0);
    bool runtimeActive = true;
    for (auto it = m_Active.begin(); it != m_Active.end(); ++it) {
        if (it->component == &component) {
            runtimeActive = it->runtimeActive;
            m_Active.erase(it);
            break;
        }
    }
    if (m_Host != nullptr) {
        if (runtimeActive) {
            m_Host->InvokeLifecycle(handle, ScriptLifecycle::OnDisable, 0.0f);
        }
        m_Host->InvokeLifecycle(handle, ScriptLifecycle::OnDestroy, 0.0f);
        m_Host->DestroyInstance(handle);
    }
}

void ScriptSystem::ResetSceneState() {
    ComponentAccess::Instance().Clear();
    if (m_Host != nullptr) {
        for (const ActiveEntry& entry : m_Active) {
            if (entry.handle == 0) {
                continue;
            }
            if (entry.runtimeActive) {
                m_Host->InvokeLifecycle(entry.handle, ScriptLifecycle::OnDisable, 0.0f);
            }
            m_Host->InvokeLifecycle(entry.handle, ScriptLifecycle::OnDestroy, 0.0f);
            m_Host->DestroyInstance(entry.handle);
            if (entry.component != nullptr) {
                entry.component->SetInstanceHandle(0);
            }
        }
    }
    m_Active.clear();
    m_Pending.clear();
    m_ActiveValid = false;
    m_ActiveGeneration = 0;
    m_BoundScene = nullptr;
    m_SceneUpdateCount = 0;
    m_LastDelta = 0.0f;
    m_ElapsedSeconds = 0.0;
}

void ScriptSystem::RefreshActiveList(Scene& scene) {
    const unsigned long long generation = ComponentStructureGeneration();
    if (m_ActiveValid && m_ActiveGeneration == generation) {
        return;
    }

    std::vector<ScriptInstanceHandle> oldHandles;
    std::unordered_map<ScriptInstanceHandle, bool> oldRuntimeActive;
    oldHandles.reserve(m_Active.size());
    for (const ActiveEntry& entry : m_Active) {
        if (entry.handle != 0) {
            oldHandles.push_back(entry.handle);
            oldRuntimeActive[entry.handle] = entry.runtimeActive;
        }
    }

    m_Active.clear();
    scene.ForEachEntity([this, &oldRuntimeActive](Entity& entity) {
        int componentIndex = 0;
        for (const auto& componentPtr : entity.Components()) {
            auto* scriptComponent = dynamic_cast<ScriptComponent*>(componentPtr.get());
            if (scriptComponent != nullptr) {
                ActiveEntry entry;
                entry.entity = entity.id;
                entry.component = scriptComponent;
                entry.handle = scriptComponent->InstanceHandle();
                entry.entityOrder = entity.order;
                entry.componentIndex = componentIndex;
                entry.executionOrder = ExecutionOrderFor(scriptComponent->ScriptName());
                if (entry.handle != 0) {
                    const auto found = oldRuntimeActive.find(entry.handle);
                    entry.runtimeActive = found != oldRuntimeActive.end() ? found->second : true;
                }
                m_Active.push_back(entry);
            }
            ++componentIndex;
        }
    });
    std::sort(m_Active.begin(), m_Active.end(),
              [](const ActiveEntry& lhs, const ActiveEntry& rhs) {
                  if (lhs.executionOrder != rhs.executionOrder) {
                      return lhs.executionOrder < rhs.executionOrder;
                  }
                  if (lhs.entityOrder != rhs.entityOrder) {
                      return lhs.entityOrder < rhs.entityOrder;
                  }
                  if (lhs.componentIndex != rhs.componentIndex) {
                      return lhs.componentIndex < rhs.componentIndex;
                  }
                  return lhs.entity.index < rhs.entity.index;
              });

    // 已从场景消失的组件：销毁对应宿主实例，防止句柄泄漏。
    if (m_Host != nullptr) {
        for (ScriptInstanceHandle old : oldHandles) {
            bool kept = false;
            for (const ActiveEntry& entry : m_Active) {
                if (entry.handle == old) {
                    kept = true;
                    break;
                }
            }
            if (!kept) {
                m_Host->DestroyInstance(old);
            }
        }
    }
    m_ActiveGeneration = generation;
    m_ActiveValid = true;
}

void ScriptSystem::SyncInstances(Scene& scene) {
    if (m_Host == nullptr) {
        return;
    }
    for (ActiveEntry& entry : m_Active) {
        if (entry.component == nullptr) {
            continue;
        }
        Entity* entity = scene.Find(entry.entity);
        if (entity == nullptr) {
            continue;
        }
        if (entry.handle != 0) {
            // 外部直接改 entity->active 的兜底（正常走安全点队列）。
            if (!entity->active && entry.runtimeActive) {
                DeactivateEntry(entry);
            } else if (entity->active && !entry.runtimeActive) {
                ActivateEntry(entry);
            }
            continue;
        }
        if (entry.createFailed || !entity->active) {
            continue;
        }
        if (!entry.component->Enabled() || entry.component->ScriptName().empty()) {
            continue;
        }
        const ScriptInstanceHandle handle = m_Host->CreateInstance(
            entry.component->ScriptName(), entry.component->Fields().dump(), entry.entity,
            entry.executionOrder, static_cast<int>(entry.entityOrder), entry.componentIndex);
        if (handle == 0) {
            entry.createFailed = true;
            entry.component->SetClassMissing(true);
            GS_LOG_WARN("脚本: 实体 '{}' 的脚本 '{}' 创建实例失败（类缺失/改名？字段块已保留）",
                        entity->name, entry.component->ScriptName());
            continue;
        }
        entry.handle = handle;
        entry.runtimeActive = true;
        entry.component->SetInstanceHandle(handle);
        entry.component->SetClassMissing(false);
        m_Host->InvokeLifecycle(handle, ScriptLifecycle::Awake, 0.0f);
        m_Host->InvokeLifecycle(handle, ScriptLifecycle::OnEnable, 0.0f);
    }
}

void ScriptSystem::DeactivateEntry(ActiveEntry& entry) {
    if (m_Host == nullptr || entry.handle == 0 || !entry.runtimeActive) {
        return;
    }
    m_Host->InvokeLifecycle(entry.handle, ScriptLifecycle::OnDisable, 0.0f);
    m_Host->SetInstanceActive(entry.handle, false);
    entry.runtimeActive = false;
}

void ScriptSystem::ActivateEntry(ActiveEntry& entry) {
    if (m_Host == nullptr || entry.handle == 0 || entry.runtimeActive) {
        return;
    }
    m_Host->SetInstanceActive(entry.handle, true);
    m_Host->InvokeLifecycle(entry.handle, ScriptLifecycle::OnEnable, 0.0f);
    entry.runtimeActive = true;
}

void ScriptSystem::ApplySetActive(Scene& scene, EntityId id, bool active) {
    Entity* entity = scene.Find(id);
    if (entity == nullptr) {
        return;
    }
    if (active) {
        entity->active = true;
        for (ActiveEntry& entry : m_Active) {
            if (entry.entity == id) {
                ActivateEntry(entry);
            }
        }
    } else {
        for (ActiveEntry& entry : m_Active) {
            if (entry.entity == id) {
                DeactivateEntry(entry);
            }
        }
        entity->active = false;
    }
}

void ScriptSystem::DestroyEntityNow(Scene& scene, EntityId id) {
    if (m_Host == nullptr) {
        return;
    }
    Entity* entity = scene.Find(id);
    if (entity == nullptr) {
        return;
    }
    for (ActiveEntry& entry : m_Active) {
        if (entry.entity != id) {
            continue;
        }
        if (entry.handle != 0) {
            if (entry.runtimeActive) {
                m_Host->InvokeLifecycle(entry.handle, ScriptLifecycle::OnDisable, 0.0f);
            }
            m_Host->InvokeLifecycle(entry.handle, ScriptLifecycle::OnDestroy, 0.0f);
            m_Host->DestroyInstance(entry.handle);
            if (entry.component != nullptr) {
                entry.component->SetInstanceHandle(0);
            }
            entry.handle = 0;
        }
    }
    m_Active.erase(std::remove_if(m_Active.begin(), m_Active.end(),
                                  [id](const ActiveEntry& entry) { return entry.entity == id; }),
                   m_Active.end());
    (void)scene.DestroyEntity(id);
}

void ScriptSystem::RequestReload(std::string assemblyPath) {
    m_ReloadRequested = true;
    m_ReloadPath = std::move(assemblyPath);
}

void ScriptSystem::ApplyPendingReload(Scene& scene) {
    if (!m_ReloadRequested) {
        return;
    }
    m_ReloadRequested = false;
    const std::string path = std::move(m_ReloadPath);
    m_ReloadPath.clear();
    if (m_Host == nullptr || path.empty()) {
        return;
    }
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const bool sceneBound = (m_BoundScene == &scene); // 播放/场景更新态才导出与重建实例
    // ① 导出当前实例字段到 C++ 块（热重载保字段值的唯一真相通路）。
    if (sceneBound) {
        FlushSnapshots(scene);
    }
    const auto t1 = Clock::now();
    // ② 补发 OnDisable/OnDestroy 并销毁实例、清组件句柄。
    for (ActiveEntry& entry : m_Active) {
        if (entry.handle != 0) {
            if (entry.runtimeActive) {
                m_Host->InvokeLifecycle(entry.handle, ScriptLifecycle::OnDisable, 0.0f);
            }
            m_Host->InvokeLifecycle(entry.handle, ScriptLifecycle::OnDestroy, 0.0f);
            m_Host->DestroyInstance(entry.handle);
            entry.handle = 0;
        }
        if (entry.component != nullptr) {
            entry.component->SetInstanceHandle(0);
        }
    }
    m_Active.clear();
    m_ActiveValid = false;
    m_ActiveGeneration = 0;
    m_ExecutionOrderCache.clear();
    const auto t2 = Clock::now();
    // ③ 卸旧程序集 → 装新程序集。
    (void)m_Host->UnloadScriptAssembly();
    const auto t3 = Clock::now();
    const bool loaded = m_Host->LoadScriptAssembly(path);
    const auto t4 = Clock::now();
    if (!loaded) {
        GS_LOG_ERROR("脚本热重载: 程序集装载失败 '{}'（字段块保留，等待修复后再次重载）", path);
        return;
    }
    for (const std::string& typeName : m_Host->ScanTypes()) {
        (void)ScriptComponent::RegisterSerializationType(typeName);
    }
    // ④ 回填：仅播放/场景更新态按 C++ 字段块重建实例（Awake/OnEnable 在 SyncInstances 内）；
    //    编辑态只换程序集与类型注册，实例留待 Play 时创建（避免非播放态跑 Awake/OnEnable）。
    if (sceneBound) {
        RefreshActiveList(scene);
        SyncInstances(scene);
    }
    const auto t5 = Clock::now();
    ++m_ReloadCount;
    auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    m_LastReloadMs = ms(t0, t5);
    GS_LOG_INFO("脚本热重载: 完成 '{}'（导出 {:.2f}ms / 销毁 {:.2f}ms / 卸载 {:.2f}ms / 装载 {:.2f}ms / 回填 {:.2f}ms，合计 {:.2f}ms，实例 {}）",
                path, ms(t0, t1), ms(t1, t2), ms(t2, t3), ms(t3, t4), ms(t4, t5),
                ms(t0, t5), m_Active.size());
}

void ScriptSystem::FlushPending(Scene& scene) {
    // 结算中产生的新请求进 m_Pending（swap 后为空），归下一帧处理。
    std::vector<PendingRequest> requests;
    requests.swap(m_Pending);
    for (const PendingRequest& request : requests) {
        switch (request.kind) {
        case PendingRequest::Kind::SetEnabled:
            // v1 未开放原生组件 enabled 切换接口；脚本 Enabled 切换走托管 Settle。
            break;
        case PendingRequest::Kind::SetActive:
            ApplySetActive(scene, request.entity, request.enabled);
            break;
        case PendingRequest::Kind::DestroyEntity:
            DestroyEntityNow(scene, request.entity);
            break;
        }
    }
    if (m_Host != nullptr) {
        m_Host->Settle();
    }
}

} // namespace gs
