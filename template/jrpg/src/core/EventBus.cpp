#include "core/EventBus.h"

#include <algorithm>
#include <atomic>

namespace jrpg {
namespace detail {

EventId AllocateEventId() noexcept {
    // 从 1 起分配：0 保留给无效值。
    static std::atomic<EventId> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

} // namespace detail

bool EventBus::IsSubscribed(SubscriptionId id) const noexcept {
    for (const auto& [eventId, channel] : m_Channels) {
        (void)eventId;
        for (const Entry& entry : channel.entries) {
            if (entry.id == id) {
                return true;
            }
        }
    }
    return false;
}

bool EventBus::Unsubscribe(SubscriptionId id) {
    if (id == kInvalidSubscription) {
        return false;
    }
    for (auto& [eventId, channel] : m_Channels) {
        (void)eventId;
        auto& entries = channel.entries;
        const auto it = std::find_if(entries.begin(), entries.end(),
                                     [id](const Entry& entry) { return entry.id == id; });
        if (it != entries.end()) {
            entries.erase(it);
            --m_EntryCount;
            return true;
        }
    }
    return false;
}

void EventBus::Clear() {
    m_Channels.clear();
    m_EntryCount = 0;
}

} // namespace jrpg
