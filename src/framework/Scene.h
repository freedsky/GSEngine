#pragma once

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/Event.h"
#include "core/SlotMap.h"
#include "core/Types.h"
#include "framework/ComponentTypeId.h"
#include "framework/Entity.h"

namespace gs {

class ISceneDrawVisitor;
class IPhysicsSystem;
struct Sprite;
struct LightCollector;

// ---- Scene ------------------------------------------------------------------
// 场景：一批实体的容器 + 生命周期驱动。
//
// 所有权：实体用 SlotMap<std::unique_ptr<Entity>> 管理（M4.3 的约定——
// Entity 禁止移动，地址必须稳定，所以容器里放指针而不是值）。
//
// 销毁是**延迟**的：DestroyEntity 只记入待销毁队列，在本帧 Update 结束时
// 统一处理。立即销毁会让"遍历实体的过程中删掉一个"踩迭代器失效——
// 这是游戏代码最常见的崩溃来源，宁可延迟一帧。
//
// 渲染（M8.2 收口）：Scene 只回答「谁要画、在世界哪、带什么参数」——遍历实体，把带
// SpriteRenderer 的实体组装成 Sprite、带 MeshRenderer 的实体组装成 MeshDrawItem，经
// ISceneDrawVisitor 交给宿主；分遍（3D/2D/UI）、排序、BeginScene/EndScene 配对全归宿主。
// Scene 不再依赖 IRenderer2D/IRenderer3D 接口，只依赖它们的纯数据类型。
class Scene {
public:
    explicit Scene(std::string sceneName = "scene") : m_Name(std::move(sceneName)) {}

    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    [[nodiscard]] const std::string& Name() const noexcept { return m_Name; }
    void SetName(std::string sceneName) { m_Name = std::move(sceneName); }

    // ---- 实体 ----

    // 创建实体并返回引用。名字/标签都可以为空。
    Entity& CreateEntity(std::string entityName = "", std::string entityTag = "");

    // 标记销毁：本帧 Update 结束时才真正删除。重复销毁、销毁不存在的 id 都是空操作。
    void DestroyEntity(EntityId id);

    [[nodiscard]] Entity* Find(EntityId id);
    [[nodiscard]] const Entity* Find(EntityId id) const;

    // 按名字查第一个匹配。名字不要求唯一（重名返回先创建的那个）。
    [[nodiscard]] Entity* FindByName(std::string_view entityName);

    // 按运行时身份 uid 查（撤销/重做命令用：跨场景快照重载仍指向同一实体）。
    // uid == 0 或找不到返回 nullptr。
    [[nodiscard]] Entity* FindByUid(u64 uid);
    [[nodiscard]] const Entity* FindByUid(u64 uid) const;

    // 场景加载还原快照的 uid 时调用：保证后续新建实体的 uid 不会与已还原的冲突。
    void ReserveUid(u64 uid) noexcept {
        if (uid >= m_NextUid) {
            m_NextUid = uid + 1;
        }
    }

    [[nodiscard]] usize EntityCount() const noexcept { return m_Entities.Size(); }

    // 遍历全部存活实体（顺序不保证，且不要在里面 DestroyEntity 之后继续用该实体——
    // 销毁是延迟的，对象还在，但语义上已经死了）。
    // 回调签名：void(Entity&)——容器里实际存的是 unique_ptr，这里解开再传，
    // 调用方不必知道容器的存储方式。
    template <class F>
    void ForEachEntity(F&& fn) {
        m_Entities.ForEach([&fn](std::unique_ptr<Entity>& entity) { fn(*entity); });
    }

    template <class F>
    void ForEachEntity(F&& fn) const {
        m_Entities.ForEach([&fn](const std::unique_ptr<Entity>& entity) { fn(*entity); });
    }

    // T1-C：汇总所有实体的 Transform 重算次数，供宿主做 HUD 诊断
    // （静态场景每帧增量应≈0；纯移动场景≈变化实体数）。只读，不改变刷新策略。
    [[nodiscard]] u64 TotalTransformRecomputeCount() const {
        u64 sum = 0;
        ForEachEntity([&sum](const Entity& entity) { sum += entity.transform.RecomputeCount(); });
        return sum;
    }

    // ---- 按组件类型批量遍历（T2-A）------------------------------------------
    // 只遍历"持有 T 的实体"，避免对所有实体逐个 Get（线性 dynamic_cast）。
    // 内部维护按类型（typeid）分组的实体索引，随组件增删惰性重建。
    // 回调签名：void(Entity&, T&)。
    template <class T, class F>
    void ForEach(F&& fn) {
        EnsureTypeIndex();
        auto it = m_TypeIndex.find(TypeIdOf<T>());
        if (it == m_TypeIndex.end()) {
            return;
        }
        const std::vector<EntityId> ids = it->second; // 拷贝：允许回调内延迟销毁实体
        for (EntityId eid : ids) {
            Entity* entity = Find(eid);
            if (entity == nullptr) {
                continue;
            }
            if (T* component = entity->Get<T>()) {
                fn(*entity, *component);
            }
        }
    }

    // 同时要求持有 T 与 U 的实体（简单的双类型交集）。回调：void(Entity&, T&, U&)。
    template <class T, class U, class F>
    void ForEachWith(F&& fn) {
        EnsureTypeIndex();
        auto it = m_TypeIndex.find(TypeIdOf<T>());
        if (it == m_TypeIndex.end()) {
            return;
        }
        const std::vector<EntityId> ids = it->second;
        for (EntityId eid : ids) {
            Entity* entity = Find(eid);
            if (entity == nullptr) {
                continue;
            }
            T* a = entity->Get<T>();
            U* b = (a != nullptr) ? entity->Get<U>() : nullptr;
            if (a != nullptr && b != nullptr) {
                fn(*entity, *a, *b);
            }
        }
    }

    // ---- 驱动 ----

    // 每帧一次：刷新世界矩阵 → 驱动各实体组件 → 处理延迟销毁。
    void Update(float deltaSeconds);

    // 仅刷新全部根到叶的世界矩阵，不驱动组件逻辑（编辑态每帧调用）。
    // 与 Update 的第 1 步相同：脏才重算，且不判 active。
    void RefreshTransforms();

    // ---- 物理系统挂钩（M9.1 §3.4）----
    // 非拥有指针；宿主持有系统生命周期并在停止/退出时 Remove。
    void AddPhysicsSystem(IPhysicsSystem* system);
    void RemovePhysicsSystem(IPhysicsSystem* system);
    [[nodiscard]] usize PhysicsSystemCount() const noexcept { return m_PhysicsSystems.size(); }

    // 物理事件队列：系统在 PostStep 中入队，宿主每帧 Update 后取走并转发给 Layer。
    void QueuePhysicsEvent(std::unique_ptr<Event> event);
    [[nodiscard]] std::vector<std::unique_ptr<Event>> DrainPhysicsEvents();
    [[nodiscard]] usize PendingPhysicsEventCount() const noexcept {
        return m_PendingPhysicsEvents.size();
    }

    // 立即兑现当前排队的延迟销毁（编辑器删除实体后、Play 快照前用）。
    // 正常主循环里不需要调：Update 的第 3 步会自动处理。
    void FlushPendingDestroy();

    // 收集本场景可见的绘制请求，按组件类型分发给宿主实现的 visitor。
    // 调用方负责分遍（3D 段/2D 段/UI 段）、清屏、BeginScene/EndScene 配对与排序策略。
    // 这里不做 active 过滤：编辑器要能看见被禁用的对象，可见性属于上层策略。
    // UI 域互斥（M8.4 §8.4.1）：带 gui::UILayout 的实体归屏幕空间 UI 段（gui::RenderUI 绘制），
    // 一律不进入世界收集；若它同时挂了 SpriteRenderer/MeshRenderer，按误配置告警一次。
    void CollectDrawables(ISceneDrawVisitor& visitor);

    // 收集本场景的光照组件（M15.0，与 CollectDrawables 对称）：
    //   - 每个带 Light 的实体输出一条 LightSample（含 active/order，不在这里过滤）；
    //   - AmbientLight 取 active 且创建序最小者；多个时只告警一次。
    // 不访问 GPU，不依赖任何渲染器接口。
    void CollectLights(LightCollector& out) const;

    // 立即清空（场景卸载时用）：所有实体组件收到 OnDetach，待销毁队列一并放弃。
    void Clear();

    // ---- 场景栈语义（SceneManager 读取；Scene 自己不用） ----
    // true：本场景之下/之上的场景不 Update / 不 Render。语义见 M4 计划。
    bool blocksUpdate = true;
    bool blocksRender = true;

private:
    [[nodiscard]] static Sprite MakeSprite(Entity& entity); // 由 SpriteRenderer + Transform 组装
    void FlushDestroyQueue();

    // T2-A：惰性重建"组件类型 -> 候选实体"索引（组件结构代次变化时重建一次）。
    void EnsureTypeIndex() const {
        const unsigned long long gen = ComponentStructureGeneration();
        if (m_TypeIndexValid && m_TypeIndexGen == gen) {
            return;
        }
        m_TypeIndex.clear();
        ForEachEntity([this](const Entity& entity) {
            for (const auto& component : entity.Components()) {
                if (component) {
                    m_TypeIndex[typeid(*component).hash_code()].push_back(entity.id);
                }
            }
        });
        m_TypeIndexGen = gen;
        m_TypeIndexValid = true;
    }

    // T2-A：组件类型索引（键 = typeid 的 hash_code），惰性构建、组件增删时失效重建。
    mutable std::unordered_map<ComponentTypeId, std::vector<EntityId>> m_TypeIndex;
    mutable unsigned long long m_TypeIndexGen = 0;
    mutable bool m_TypeIndexValid = false;

    std::string m_Name;
    SlotMap<std::unique_ptr<Entity>> m_Entities;
    std::vector<EntityId> m_PendingDestroy;
    std::vector<IPhysicsSystem*> m_PhysicsSystems;
    std::vector<std::unique_ptr<Event>> m_PendingPhysicsEvents;
    // 下一个要分配的创建序（Entity::order）。单调递增、删除不回退，Clear() 重置为 1。
    u64 m_NextOrder = 1;
    // 下一个要分配的运行时身份（Entity::uid）。单调递增、删除不回退，Clear() **不**重置：
    // 跨快照重载后旧 uid 不能被新实体复用，否则撤销命令会指向错误的实体。
    u64 m_NextUid = 1;
};

} // namespace gs
