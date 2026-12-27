#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "core/Log.h"
#include "core/SlotMap.h"
#include "core/Types.h"
#include "framework/Component.h"
#include "framework/ComponentTypeId.h"
#include "framework/Transform.h"

namespace gs {

// 实体身份就是世代句柄。framework 层给它起个领域名——Scene 的实体容器是
// SlotMap<std::unique_ptr<Entity>>，EntityId 与 Handle 完全兼容。
using EntityId = Handle;

// ---- Entity -----------------------------------------------------------------
// 实体：身份 + 名字/标签 + 固有 Transform + 一组组件。
//
// 内存与地址稳定性（重要）：
//   本类**禁止拷贝与移动**。原因：Transform 的 parent/children 存的是原始指针，
//   实体一旦搬移，父子指针全部悬空（而且表现是随机崩溃，极难追溯）。
//   所以所有权约定为 unique_ptr：Scene 用 SlotMap<std::unique_ptr<Entity>>
//   管理，vector 扩容搬移的是指针对象，实体本体在堆上地址恒定。
//
// 组件访问：组件数 ≤ 8，线性查找 + dynamic_cast。Get<T>() 返回第一个匹配；
// Add<T> 遇到同类型已存在时**替换并告警**（不静默双份——两份的行为取决于
// 查找顺序，是最难查的那类 bug）。
class Entity {
public:
    Entity() = default;
    explicit Entity(std::string entityName) : name(std::move(entityName)) {}

    // 见类注释：地址必须稳定，禁止搬移。
    Entity(const Entity&) = delete;
    Entity& operator=(const Entity&) = delete;
    Entity(Entity&&) = delete;
    Entity& operator=(Entity&&) = delete;

    // ---- 数据 ----
    // id 由 Scene 在创建后填入；独立使用的 Entity 保持空句柄也无妨。
    EntityId id;
    std::string name;
    std::string tag;
    // false 的实体不参与 Update（渲染与否由场景决定——编辑器里要能看见被禁用的对象）。
    bool active = true;

    // 创建序：由 Scene 在 CreateEntity 时单调递增分配（1 起，删除不回退，Clear 归 1）。
    // 只服务"稳定顺序"——层级树显示与存档写出都按它排；**不进 JSON**，文件里的数组顺序
    // 才是事实来源，加载时按文件顺序重新创建，order 自然还原成 1..n。
    // 为什么不用 id.index：SlotMap 的槽位按 LIFO 复用，重载/重建时 id.index 会逆序，
    // 而 id.index 是内存复用的实现细节，不该拿来当顺序语义。
    u64 order = 0;

    // 撤销/重做用的运行时身份：由 Scene 在 CreateEntity 时单调递增分配（1 起，Clear 不重置）。
    // 与 EntityId（槽位世代句柄）不同，uid 在整场景快照重载（结构撤销 / 重做 / 播放停止）
    // 后仍保持不变——撤销命令存 uid 而不是 EntityId，重载后照样能找回同一个实体。
    // 普通存档不写它；只有撤销用的结构快照会写进临时字段 "_uid"。
    u64 uid = 0;

    // Transform 是固有属性而不是组件：每个实体必然有位置，层级关系也挂在它上面。
    Transform transform;

    // ---- 组件 ----

    // 添加并返回引用。同类型已存在 → 先 OnDetach 旧组件、移除、再添加新的，并告警。
    template <class T, class... Args>
    T& Add(Args&&... args) {
        static_assert(std::is_base_of_v<Component, T>, "Add<T> 的 T 必须是 Component 子类");

        for (auto it = m_Components.begin(); it != m_Components.end(); ++it) {
            if (auto* existing = dynamic_cast<T*>(it->get())) {
                GS_LOG_WARN("Entity '{}': 重复添加组件 '{}'，旧组件被替换", name,
                             existing->TypeName());
                existing->OnDetach();
                m_Components.erase(it);
                break;
            }
        }

        auto component = std::make_unique<T>(std::forward<Args>(args)...);
        T& ref = *component;
        ref.OnAttach();
        m_Components.push_back(std::move(component));
        BumpComponentStructureGeneration();
        return ref;
    }

    // 按运行时类型添加（序列化 / 编辑器用）：工厂造好实例，这里只负责挂上去。
    // 模板版 Add<T> 在编译期就知道类型，而存档里只有 "type" 字符串——只能用
    // TypeName() 内容比较判重（与模板版的 dynamic_cast 语义一致）。
    // 返回 false 表示传入空指针（什么都没做）。
    bool Add(std::unique_ptr<Component> component);

    template <class T>
    [[nodiscard]] T* Get() {
        for (auto& component : m_Components) {
            if (auto* typed = dynamic_cast<T*>(component.get())) {
                return typed;
            }
        }
        return nullptr;
    }

    template <class T>
    [[nodiscard]] const T* Get() const {
        return const_cast<Entity*>(this)->Get<T>();
    }

    template <class T>
    [[nodiscard]] bool Has() const {
        return Get<T>() != nullptr;
    }

    // 按类型名判断（序列化加载"未知组件跳过"、脚本/数据驱动逻辑用）。
    [[nodiscard]] bool Has(std::string_view typeName) const;

    // 移除并销毁组件（触发 OnDetach）。不存在返回 false。
    template <class T>
    bool Remove() {
        for (auto it = m_Components.begin(); it != m_Components.end(); ++it) {
            if (dynamic_cast<T*>(it->get()) != nullptr) {
                (*it)->OnDetach();
                m_Components.erase(it);
                BumpComponentStructureGeneration();
                return true;
            }
        }
        return false;
    }

    // 每帧更新本实体的全部组件（active=false 时整实体跳过）。
    void Update(float deltaSeconds);

    // 移除全部组件（销毁实体前调用，保证每个组件都收到 OnDetach）。
    void ClearComponents();

    [[nodiscard]] const std::vector<std::unique_ptr<Component>>& Components() const noexcept {
        return m_Components;
    }

private:
    std::vector<std::unique_ptr<Component>> m_Components;
};

} // namespace gs
