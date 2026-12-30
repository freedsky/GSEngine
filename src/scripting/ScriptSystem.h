#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "core/Types.h"
#include "framework/ComponentTypeId.h"
#include "scripting/IScriptHost.h"

namespace gs {

class Entity;
class Scene;
class ScriptComponent;
class IInput;

// ---- ScriptSystem -----------------------------------------------------------
// 脚本层的场景级驱动：活跃列表（执行序）、实例生命周期、安全点挂起队列、时间与输入上下文。
// 单例：Scene::Update 尾部钩子无需持有系统指针。
// 未接线（Host()==nullptr）时所有入口直接返回——老宿主/纯数据场景零开销零行为差。
class ScriptSystem {
public:
    static ScriptSystem& Instance();

    void SetHost(IScriptHost* host);
    [[nodiscard]] IScriptHost* Host() const noexcept { return m_Host; }
    [[nodiscard]] bool HasHost() const noexcept { return m_Host != nullptr; }

    // 宿主上下文：当前场景由 OnSceneUpdate 绑定；输入由编辑器/游戏主循环注入。
    void SetInput(const IInput* input) noexcept { m_Input = input; }
    [[nodiscard]] const IInput* Input() const noexcept { return m_Input; }
    [[nodiscard]] Scene* CurrentScene() const noexcept { return m_BoundScene; }
    [[nodiscard]] float LastDeltaSeconds() const noexcept { return m_LastDelta; }
    [[nodiscard]] double ElapsedSeconds() const noexcept { return m_ElapsedSeconds; }

    // ---- 安全点挂起请求（脚本/API 调用入队，本帧末 FlushPending 结算）----
    void RequestSetEnabled(EntityId id, bool enabled);
    void RequestSetActive(EntityId id, bool active);
    void RequestDestroy(EntityId id);
    [[nodiscard]] usize PendingRequestCount() const noexcept { return m_Pending.size(); }

    // ---- 场景更新尾部钩子 ----
    // 顺序：活跃列表/实例同步（Awake→OnEnable）→ Tick（Start 懒调+Update）→ LateUpdate
    //       → 安全点结算（SetActive/Destroy/脚本 Enabled 切换）。
    void OnSceneUpdate(Scene& scene, float deltaSeconds);

    // 逐实例导出字段快照写回 C++ 侧块（存档前/重载前/停播前）。
    void FlushSnapshots(Scene& scene);

    // 组件从实体移除/场景清空时由 ScriptComponent::OnDetach 通知：补发 OnDisable/OnDestroy 并销毁实例。
    void OnComponentDetached(ScriptComponent& component);

    // 场景整体更换/关闭时重置场景级状态并销毁宿主实例（不清宿主指针）。
    void ResetSceneState();

    // ---- S4.5 热重载（安全点结算：导出字段 → 卸旧 ALC → 装新 → 重建实例回填）----
    void RequestReload(std::string assemblyPath);
    [[nodiscard]] bool HasPendingReload() const noexcept { return m_ReloadRequested; }
    [[nodiscard]] const std::string& PendingReloadPath() const noexcept { return m_ReloadPath; }
    // 在安全点执行挂起的重载；播放中由 OnSceneUpdate 尾部自动调用，编辑态由编辑器显式调用。
    void ApplyPendingReload(Scene& scene);
    [[nodiscard]] u64 ReloadCount() const noexcept { return m_ReloadCount; }
    [[nodiscard]] double LastReloadMs() const noexcept { return m_LastReloadMs; }

    [[nodiscard]] usize ActiveCount() const noexcept { return m_Active.size(); }
    [[nodiscard]] u64 SceneUpdateCount() const noexcept { return m_SceneUpdateCount; }
    [[nodiscard]] bool IsSceneActive() const noexcept { return m_BoundScene != nullptr; }

private:
    ScriptSystem() = default;

    struct ActiveEntry {
        EntityId entity{};
        ScriptComponent* component = nullptr;
        ScriptInstanceHandle handle = 0;
        bool createFailed = false;
        bool runtimeActive = true;
        int executionOrder = 0;
        u64 entityOrder = 0;
        int componentIndex = 0;
    };
    struct PendingRequest {
        enum class Kind : u8 { SetEnabled, SetActive, DestroyEntity };
        Kind kind = Kind::DestroyEntity;
        EntityId entity{};
        bool enabled = true;
    };

    void RefreshActiveList(Scene& scene);
    void SyncInstances(Scene& scene);
    void FlushPending(Scene& scene);
    void DeactivateEntry(ActiveEntry& entry);
    void ActivateEntry(ActiveEntry& entry);
    void ApplySetActive(Scene& scene, EntityId id, bool active);
    void DestroyEntityNow(Scene& scene, EntityId id);
    [[nodiscard]] int ExecutionOrderFor(const std::string& scriptName);

    IScriptHost* m_Host = nullptr;
    const IInput* m_Input = nullptr;
    std::vector<ActiveEntry> m_Active;
    std::vector<PendingRequest> m_Pending;
    std::unordered_map<std::string, int> m_ExecutionOrderCache;
    bool m_ActiveValid = false;
    unsigned long long m_ActiveGeneration = 0;
    Scene* m_BoundScene = nullptr;
    u64 m_SceneUpdateCount = 0;
    float m_LastDelta = 0.0f;
    double m_ElapsedSeconds = 0.0;
    bool m_ReloadRequested = false;
    std::string m_ReloadPath;
    u64 m_ReloadCount = 0;
    double m_LastReloadMs = 0.0;
};

} // namespace gs
