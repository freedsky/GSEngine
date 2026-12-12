#pragma once

#include <utility>
#include <vector>

#include "core/Types.h"

namespace eva {

// ---- Handle -----------------------------------------------------------------
// 世代句柄：槽位索引 + 世代计数。
//
// 为什么需要世代：SlotMap 删除后会复用槽位。如果只存 index，旧句柄会"复活"
// 成新实体——剧情系统里"让某个 NPC 消失"的引用，可能在半小时后指向一个宝箱。
// generation 在每次复用时 +1，旧句柄 Valid() 返回 false，引用就此失效。
//
// 与模板无关：Handle 里只有两个整数，不随 SlotMap<T> 的 T 变化。
// 各领域用 using 起领域名（framework 里 EntityId = Handle），core 不反向依赖上层。
//
// generation == 0 只出现在默认构造的"空句柄"上——槽位的世代从 1 开始，
// 所以空句柄永远无效，不需要额外的 IsValid 标志位。
struct Handle {
    u32 index = 0;
    u32 generation = 0;

    [[nodiscard]] constexpr bool IsNull() const noexcept { return generation == 0; }
};

constexpr bool operator==(const Handle& lhs, const Handle& rhs) noexcept {
    return lhs.index == rhs.index && lhs.generation == rhs.generation;
}

constexpr bool operator!=(const Handle& lhs, const Handle& rhs) noexcept {
    return !(lhs == rhs);
}

// ---- SlotMap ----------------------------------------------------------------
// 世代句柄容器：O(1) 增删查，句柄稳定，删除不搬移其他元素。
//
// 为什么不用 std::vector 直接存实体：删除中间元素要么搬移（其他实体的下标全变，
// 所有引用悬空），要么留洞（遍历要跳过，且"下标即身份"会复用错乱）。
// SlotMap 用"槽位 + 世代"同时解决：下标稳定可复用，世代守卫旧句柄。
//
// 内存策略：**不缩容**。实体数量上限几百到几千，vector 不回收内存无所谓；
// 换来的是 Handle 永不失效到"索引越界"的程度——Get 最多拿到世代不匹配，
// 不会读到未定义内存。

template <class T>
class SlotMap {
public:
    // 存入一个值，返回它的句柄。优先复用已释放的槽位（LIFO，缓存友好）。
    Handle Create(T value);

    // 销毁一个句柄。无效句柄 / 已销毁句柄是静默空操作（与 Stop 一样是常态）。
    void Destroy(Handle handle);

    // 世代不匹配（或已销毁）返回 nullptr。这是"引用是否还活着"的唯一判据。
    [[nodiscard]] T* Get(Handle handle) noexcept;
    [[nodiscard]] const T* Get(Handle handle) const noexcept;

    [[nodiscard]] bool Valid(Handle handle) const noexcept;

    // 当前存活的元素数量。
    [[nodiscard]] usize Size() const noexcept { return m_AliveCount; }

    // 遍历所有存活元素。fn 签名：void(T&)。
    // 遍历中**不要** Destroy 当前元素之外还改变槽位数组的操作；
    // "遍历中删除"请收集句柄、遍历结束后统一删（Scene 的延迟销毁就是这么做）。
    template <class F>
    void ForEach(F&& fn);

    template <class F>
    void ForEach(F&& fn) const;

    // 销毁全部元素。旧句柄全部失效（世代照常 +1）。
    void Clear();

private:
    struct Slot {
        T value{};
        u32 generation = 1; // 从 1 开始：0 留给空句柄，保证它永远无效
        bool alive = false;
    };

    // 由句柄定位槽位。世代不匹配或越界返回 SIZE_MAX。
    [[nodiscard]] usize FindSlot(Handle handle) const noexcept;

    std::vector<Slot> m_Slots;
    std::vector<u32> m_Free;  // 已释放槽位的索引，LIFO 复用
    usize m_AliveCount = 0;
};

// ---- 实现 -------------------------------------------------------------------

template <class T>
Handle SlotMap<T>::Create(T value) {
    u32 index;
    if (!m_Free.empty()) {
        index = m_Free.back();
        m_Free.pop_back();
    } else {
        index = static_cast<u32>(m_Slots.size());
        m_Slots.emplace_back();
    }

    Slot& slot = m_Slots[index];
    slot.value = std::move(value);
    slot.alive = true;
    ++m_AliveCount;

    return Handle{index, slot.generation};
}

template <class T>
void SlotMap<T>::Destroy(Handle handle) {
    const usize slotIndex = FindSlot(handle);
    if (slotIndex == static_cast<usize>(-1)) {
        return; // 世代不匹配 / 空句柄 / 越界：已失效的引用，静默忽略
    }
    Slot& slot = m_Slots[slotIndex];
    slot.alive = false;
    ++slot.generation;      // 世代 +1：所有旧句柄就此失效
    m_Free.push_back(static_cast<u32>(slotIndex));
    --m_AliveCount;
}

template <class T>
usize SlotMap<T>::FindSlot(Handle handle) const noexcept {
    if (handle.IsNull()) {
        return static_cast<usize>(-1);
    }
    if (handle.index >= m_Slots.size()) {
        return static_cast<usize>(-1);
    }
    const Slot& slot = m_Slots[handle.index];
    if (!slot.alive || slot.generation != handle.generation) {
        return static_cast<usize>(-1);
    }
    return handle.index;
}

template <class T>
T* SlotMap<T>::Get(Handle handle) noexcept {
    const usize slotIndex = FindSlot(handle);
    return slotIndex == static_cast<usize>(-1) ? nullptr : &m_Slots[slotIndex].value;
}

template <class T>
const T* SlotMap<T>::Get(Handle handle) const noexcept {
    return const_cast<SlotMap*>(this)->Get(handle);
}

template <class T>
bool SlotMap<T>::Valid(Handle handle) const noexcept {
    return FindSlot(handle) != static_cast<usize>(-1);
}

template <class T>
template <class F>
void SlotMap<T>::ForEach(F&& fn) {
    for (Slot& slot : m_Slots) {
        if (slot.alive) {
            fn(slot.value);
        }
    }
}

template <class T>
template <class F>
void SlotMap<T>::ForEach(F&& fn) const {
    for (const Slot& slot : m_Slots) {
        if (slot.alive) {
            fn(slot.value);
        }
    }
}

template <class T>
void SlotMap<T>::Clear() {
    for (Slot& slot : m_Slots) {
        if (slot.alive) {
            slot.alive = false;
            ++slot.generation; // 与 Destroy 同理：Clear 后旧句柄必须全部失效
        }
    }
    m_Free.clear();
    // 全部索引重新入自由表（按序，下次 Create 从头复用）。
    m_Free.reserve(m_Slots.size());
    for (u32 i = 0; i < m_Slots.size(); ++i) {
        m_Free.push_back(i);
    }
    m_AliveCount = 0;
}

} // namespace eva
