#pragma once

// 框架级上下文：持有事件总线、逻辑时钟、随机数、状态栈、存档管理器与各 system 实例。
//
// 生命周期：由 JRPGRuntime 在 Layer::OnAttach 内创建、OnDetach 内销毁；
// 框架不新增任何全局单例（引擎已自认全局静态状态多，框架层不再加码），
// 同时给无头测试一个天然隔离点：每个测试 new 一个 GameContext 即可互不串状态。
//
// system 实例约定：
//   - 每种类型最多一个实例，按创建顺序保存，ClearSystems/析构时按逆序销毁；
//   - GetSystem<T>() 找不到返回 nullptr；
//   - 本类只保管生命周期，不规定 system 接口（F1 各系统自行定义 Attach/Detach 约定）。

#include <cstdint>
#include <memory>
#include <type_traits>
#include <typeindex>
#include <typeinfo>
#include <utility>
#include <vector>

#include "core/EventBus.h"
#include "core/GameStateStack.h"
#include "core/LogicClock.h"
#include "core/Rng.h"
#include "core/SaveManager.h"

namespace jrpg {

class GameContext {
public:
    explicit GameContext(std::uint64_t rngSeed = Rng::kDefaultSeed);
    ~GameContext();
    GameContext(const GameContext&) = delete;
    GameContext& operator=(const GameContext&) = delete;

    [[nodiscard]] EventBus& Events() noexcept { return m_Events; }
    [[nodiscard]] const EventBus& Events() const noexcept { return m_Events; }
    [[nodiscard]] LogicClock& Clock() noexcept { return m_Clock; }
    [[nodiscard]] const LogicClock& Clock() const noexcept { return m_Clock; }
    [[nodiscard]] Rng& Random() noexcept { return m_Random; }
    [[nodiscard]] const Rng& Random() const noexcept { return m_Random; }
    [[nodiscard]] GameStateStack& States() noexcept { return m_States; }
    [[nodiscard]] const GameStateStack& States() const noexcept { return m_States; }
    [[nodiscard]] SaveManager& Saves() noexcept { return m_Saves; }
    [[nodiscard]] const SaveManager& Saves() const noexcept { return m_Saves; }

    // 创建并持有 system；同类型已存在时直接返回已有实例（不重复构造）。
    template <typename System, typename... Args>
    System& EmplaceSystem(Args&&... args) {
        const std::type_index key(typeid(System));
        for (SystemEntry& entry : m_Systems) {
            if (entry.type == key) {
                return *static_cast<System*>(entry.instance.get());
            }
        }
        static_assert(std::is_constructible_v<System, Args...>,
                      "System 必须能用给定参数构造");
        System* raw = new System(std::forward<Args>(args)...);
        SystemEntry entry;
        entry.type = key;
        entry.instance = std::shared_ptr<void>(raw, [](void* pointer) {
            delete static_cast<System*>(pointer);
        });
        m_Systems.push_back(std::move(entry));
        return *raw;
    }

    template <typename System>
    [[nodiscard]] System* GetSystem() noexcept {
        const std::type_index key(typeid(System));
        for (SystemEntry& entry : m_Systems) {
            if (entry.type == key) {
                return static_cast<System*>(entry.instance.get());
            }
        }
        return nullptr;
    }

    template <typename System>
    [[nodiscard]] const System* GetSystem() const noexcept {
        const std::type_index key(typeid(System));
        for (const SystemEntry& entry : m_Systems) {
            if (entry.type == key) {
                return static_cast<const System*>(entry.instance.get());
            }
        }
        return nullptr;
    }

    template <typename System>
    bool RemoveSystem() noexcept {
        const std::type_index key(typeid(System));
        for (auto it = m_Systems.begin(); it != m_Systems.end(); ++it) {
            if (it->type == key) {
                m_Systems.erase(it);
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] std::size_t SystemCount() const noexcept { return m_Systems.size(); }

    // 按创建逆序销毁全部 system。
    void ClearSystems() noexcept;

private:
    struct SystemEntry {
        std::type_index type = typeid(void);
        // type-erased 所有权：销毁时调用创建处绑定的类型化 deleter。
        std::shared_ptr<void> instance;
    };

    EventBus m_Events;
    LogicClock m_Clock;
    Rng m_Random;
    GameStateStack m_States;
    SaveManager m_Saves;
    std::vector<SystemEntry> m_Systems;
};

} // namespace jrpg
