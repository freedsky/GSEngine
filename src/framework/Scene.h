#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/SlotMap.h"
#include "core/Types.h"
#include "framework/Entity.h"

namespace gs {

class IRenderer2D;
struct Sprite;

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
// 渲染：遍历带 SpriteRenderer 的实体逐个提交 Sprite，排序交给渲染器的
// SpriteBatch（排序键 layer|order|texture|y|sequence）。Scene 不自己排序——
// 排序键与合批规则属于渲染层，两处各写一份迟早不一致。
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

    // ---- 驱动 ----

    // 每帧一次：刷新世界矩阵 → 驱动各实体组件 → 处理延迟销毁。
    void Update(float deltaSeconds);

    // 仅刷新全部根到叶的世界矩阵，不驱动组件逻辑（编辑态每帧调用）。
    // 与 Update 的第 1 步相同：脏才重算，且不判 active。
    void RefreshTransforms();

    // 立即兑现当前排队的延迟销毁（编辑器删除实体后、Play 快照前用）。
    // 正常主循环里不需要调：Update 的第 3 步会自动处理。
    void FlushPendingDestroy();

    // 提交本场景可见的 Sprite。调用方负责 BeginScene/EndScene 与清屏。
    void Render(IRenderer2D& renderer);

    // 立即清空（场景卸载时用）：所有实体组件收到 OnDetach，待销毁队列一并放弃。
    void Clear();

    // ---- 场景栈语义（SceneManager 读取；Scene 自己不用） ----
    // true：本场景之下/之上的场景不 Update / 不 Render。语义见 M4 计划。
    bool blocksUpdate = true;
    bool blocksRender = true;

private:
    [[nodiscard]] static Sprite MakeSprite(Entity& entity); // 由 SpriteRenderer + Transform 组装
    void FlushDestroyQueue();

    std::string m_Name;
    SlotMap<std::unique_ptr<Entity>> m_Entities;
    std::vector<EntityId> m_PendingDestroy;
    // 下一个要分配的创建序（Entity::order）。单调递增、删除不回退，Clear() 重置为 1。
    u64 m_NextOrder = 1;
};

} // namespace gs
