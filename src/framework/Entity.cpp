#include "framework/Entity.h"

namespace gs {

void Entity::Update(float deltaSeconds) {
    // 禁用实体整实体跳过：active 的语义就是"不参与逻辑"。
    if (!active) {
        return;
    }

    // 索引遍历而不是范围 for：组件数是个位数，每轮重取 size 的代价可以忽略，
    // 换来的是"某组件在自己的 Update 里把自己移除"时不会踩迭代器失效。
    // （会漏掉被移除位置上的下一个组件一帧，属于可接受的容错——
    //  正常情况下"在 Update 里增删组件"应该延迟到场景层做。）
    for (usize i = 0; i < m_Components.size(); ++i) {
        m_Components[i]->Update(*this, deltaSeconds);
    }
}

void Entity::ClearComponents() {
    // 先全部 OnDetach 再统一销毁：组件在 OnDetach 里可能还想访问兄弟组件的状态，
    // 边 detach 边 erase 会让后面的组件看到"已经少了一半"的世界。
    for (auto& component : m_Components) {
        component->OnDetach();
    }
    m_Components.clear();
    BumpComponentStructureGeneration();
}

bool Entity::Add(std::unique_ptr<Component> component) {
    if (component == nullptr) {
        return false;
    }

    // 判重按类型名内容比较：运行时才知道类型时没有 T 可以做 dynamic_cast，
    // 而 TypeName() 对同一类型是稳定的（内容比较，不受跨 TU 字面量地址影响）。
    const std::string_view typeName = component->TypeName();
    for (auto it = m_Components.begin(); it != m_Components.end(); ++it) {
        if ((*it)->TypeName() == typeName) {
            GS_LOG_WARN("Entity '{}': 重复添加组件 '{}'，旧组件被替换", name, typeName);
            (*it)->OnDetach();
            m_Components.erase(it);
            break;
        }
    }

    component->OnAttach();
    m_Components.push_back(std::move(component));
    BumpComponentStructureGeneration();
    return true;
}

bool Entity::Has(std::string_view typeName) const {
    for (const auto& component : m_Components) {
        if (component->TypeName() == typeName) {
            return true;
        }
    }
    return false;
}

} // namespace gs
