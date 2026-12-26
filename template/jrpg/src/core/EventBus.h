#pragma once

// 框架内事件总线：类型安全的发布/订阅。
//
// 为什么不复用引擎 EventType 枚举：
//   引擎 EventType 是封闭枚举（窗口/键鼠/物理），玩法事件（TurnStarted、DamageApplied…）
//   会无限增长，不该反向进入引擎。框架自管一套进程内事件 ID，项目在自己的类型上直接订阅。
//
// 约束：
//   - 不新增全局单例：EventBus 是 GameContext 的成员，随 Layer 创建/销毁；
//   - 事件 ID 在首次使用某事件类型时惰性分配（函数内静态量），不做全局对象自注册；
//   - 回调在发布线程同步执行；发布期间退订/再订阅安全（分发使用快照 + 退订过滤）。

#include <cstdint>
#include <functional>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace jrpg {

using EventId = std::uint32_t;
using SubscriptionId = std::uint32_t;
inline constexpr SubscriptionId kInvalidSubscription = 0;

namespace detail {
EventId AllocateEventId() noexcept;

template <typename Event>
EventId EventIdOf() noexcept {
    static const EventId id = AllocateEventId();
    return id;
}
} // namespace detail

class EventBus {
public:
    EventBus() = default;
    ~EventBus() = default;
    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // 订阅 Event 类型事件；handler 为空返回 kInvalidSubscription。
    // 返回的 SubscriptionId 在整个 EventBus 生命周期内唯一，用于 Unsubscribe。
    template <typename Event>
    SubscriptionId Subscribe(std::function<void(const Event&)> handler) {
        if (!handler) {
            return kInvalidSubscription;
        }
        const SubscriptionId id = m_NextSubscriptionId++;
        Channel& channel = m_Channels[detail::EventIdOf<Event>()];
        channel.entries.push_back(Entry{
            id,
            [fn = std::move(handler)](const void* event) {
                fn(*static_cast<const Event*>(event));
            },
        });
        ++m_EntryCount;
        return id;
    }

    // 发布事件：同步调用该类型的全部订阅者（按订阅顺序）。
    // 发布期间某个订阅者被退订，后续条目会在调用前被跳过；新增订阅从下一次发布开始生效。
    template <typename Event>
    void Publish(const Event& event) {
        const auto it = m_Channels.find(detail::EventIdOf<Event>());
        if (it == m_Channels.end()) {
            return;
        }
        // 拷贝一份条目列表：回调内部退订/再订阅不会使本轮迭代器失效。
        const std::vector<Entry> snapshot = it->second.entries;
        const void* pointer = &event;
        for (const Entry& entry : snapshot) {
            if (!IsSubscribed(entry.id)) {
                continue;
            }
            entry.invoke(pointer);
        }
    }

    // 退订。存在并移除返回 true；无效或已退订返回 false。
    bool Unsubscribe(SubscriptionId id);

    // 某事件类型当前订阅者数量。
    template <typename Event>
    std::size_t SubscriberCount() const noexcept {
        const auto it = m_Channels.find(detail::EventIdOf<Event>());
        return it == m_Channels.end() ? 0 : it->second.entries.size();
    }

    // 全部事件类型的订阅者总数。
    [[nodiscard]] std::size_t HandlerCount() const noexcept { return m_EntryCount; }

    // 清空所有订阅（GameContext 销毁时自动发生；也用于状态重置）。
    void Clear();

private:
    struct Entry {
        SubscriptionId id = kInvalidSubscription;
        std::function<void(const void*)> invoke;
    };

    struct Channel {
        std::vector<Entry> entries;
    };

    [[nodiscard]] bool IsSubscribed(SubscriptionId id) const noexcept;

    std::unordered_map<EventId, Channel> m_Channels;
    SubscriptionId m_NextSubscriptionId = 1;
    std::size_t m_EntryCount = 0;
};

} // namespace jrpg
