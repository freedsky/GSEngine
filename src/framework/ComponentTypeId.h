#pragma once

#include <atomic>
#include <cstddef>
#include <typeinfo>

namespace gs {

// ---- 组件类型标识（T2-A）-----------------------------------------------------
// 用 typeid 的 hash_code 作为"组件类型 ID"：同一进程内对同一具体类型稳定，
// 无需手工登记、不改动现有类型系统（TypeName() 仍用于序列化，两者互不替代）。
//
// 仅用于 Scene 的"按组件类型批量遍历"索引键。索引通过下面的"结构代次"惰性失效：
// Entity 每次增删组件都会 Bump，Scene 下次遍历时发现代次变化就重建一次索引。
using ComponentTypeId = std::size_t;

// 组件结构代次：仅为索引失效信号（over-invalidate 是安全的），不承载业务逻辑。
// 用函数内 static 的 inline 访问器，保证跨 TU 唯一实例，且无需新增 .cpp。
inline std::atomic<unsigned long long>& ComponentStructureGenCounter() noexcept {
    static std::atomic<unsigned long long> counter{0};
    return counter;
}
[[nodiscard]] inline unsigned long long ComponentStructureGeneration() noexcept {
    return ComponentStructureGenCounter().load(std::memory_order_relaxed);
}
inline void BumpComponentStructureGeneration() noexcept {
    ComponentStructureGenCounter().fetch_add(1, std::memory_order_relaxed);
}

// 取具体类型的组件 ID（T 需为完整类型；对多态类型等价于 typeid(*instance).hash_code()）。
template <class T>
[[nodiscard]] inline ComponentTypeId TypeIdOf() noexcept {
    return typeid(T).hash_code();
}

} // namespace gs
