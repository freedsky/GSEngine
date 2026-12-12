#pragma once

#include <string_view>

#include <nlohmann/json.hpp>

#include "core/Types.h"

namespace eva {

class Entity;

// ---- Component --------------------------------------------------------------
// 组件基类：实体的"能力片段"（渲染、动画、碰撞……）。
//
// 为什么组件用虚基类 + 线性数组，而不是 ECS 的类型索引数组：
//   每个实体的组件数 ≤ 8，`vector<unique_ptr<Component>>` + 类型匹配已经
//   比 map/索引数组更快（缓存友好、无哈希），代码量也少一个数量级。
//   真到了万级实体、每帧全量遍历组件的时候再考虑分桶（计划 M4 风险表）。
//
// 两条铁律（违反会得到悬空指针，且往往在半小时后才崩）：
//   1. 组件**不持有 Entity***——实体的地址会随容器搬移/销毁变化。
//      需要访问所属实体时用 Update 的 owner 参数（每帧现给，不会过时）。
//   2. 组件之间同理：需要兄弟组件时在 Update 里用 owner.Get<T>() 现查，
//      不缓存指针（兄弟可能比你先被移除）。
class Component {
public:
    virtual ~Component() = default;

    Component(const Component&) = delete;
    Component& operator=(const Component&) = delete;

    // 类型名：序列化的 "type" 字段、按名查找、日志都用它。
    // 返回 string_view 而不是比较指针：同一字符串字面量在不同编译单元里
    // 不一定同地址，指针比较会在"组件定义在 A.cpp、序列化在 B.cpp"时错判。
    [[nodiscard]] virtual std::string_view TypeName() const noexcept = 0;

    // 生命周期：加入实体 / 从实体移除时各调用一次。默认空操作。
    // 不传 Entity 的理由：这两个时机组件通常只需要初始化/清理自己的资源；
    // 要访问实体就说明它需要"持续"的关联，那种需求属于 Update 的 owner。
    virtual void OnAttach() {}
    virtual void OnDetach() {}

    // 每帧更新。带 owner：这是组件访问所属实体与兄弟组件的唯一正规途径。
    // 默认空实现——纯数据组件（如标记组件）不需要逐帧做什么。
    virtual void Update(Entity& owner, float deltaSeconds) {
        EVA_UNUSED(owner);
        EVA_UNUSED(deltaSeconds);
    }

    // ---- 序列化 ----
    // 每个组件自己负责自己那一份参数，SceneSerializer 只做分发。
    // 这样加一个新组件 = 加一个类，序列化层不用改（开闭原则的落点）。
    //
    // ToJson 输出的是"组件参数"对象，不含 type 字段——type 由序列化层加。
    virtual void ToJson(nlohmann::json& out) const { EVA_UNUSED(out); }

    // 返回 false 表示数据不合法（缺字段、类型不对）。
    // 序列化层据此决定"跳过该组件并警告"还是"保留默认值继续"。
    virtual bool FromJson(const nlohmann::json& in) {
        EVA_UNUSED(in);
        return true;
    }

protected:
    // 只允许派生类构造：基类本身没有意义，且 unique_ptr<Component> 的
    // 删除必须走虚析构（已在上面保证）。
    Component() = default;
};

} // namespace eva
