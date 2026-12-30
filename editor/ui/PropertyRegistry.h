#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "core/SlotMap.h"
#include "framework/Entity.h"

namespace gs {
class Component;
class Scene;
}

namespace gs::editor {

// 属性可编辑性：同一套绘制函数在两态复用（M2 只用到 ReadOnly，M3 起 Inspector 在编辑态传 Edit）。
enum class PropertyMode { ReadOnly, Edit };

// 字段编辑会话（由 InspectorPanel 实现）：把"控件编辑结束"事件回传给面板，
// 面板结合"逐帧 JSON 差异"判定一次编辑手势的开始/结束，结束时才入栈一条命令
// （拖动中只写组件、实时预览，不入栈 → 一次拖拽 = 一条撤销）。
class PropertyEditSession {
public:
    virtual ~PropertyEditSession() = default;
    // 某个字段控件编辑结束（拖动松开 / 输入框失焦或回车 / 复选点击完成）。
    virtual void OnFieldCommitted() = 0;
};

// 每次 Draw 的上下文：编辑会话 + 面板间只读数据。
struct PropertyDrawContext {
    PropertyEditSession* edit = nullptr;     // 只读态为 nullptr
    const std::string* pickedAsset = nullptr; // 项目面板当前选中项（「使用所选」按钮读它）
    EntityId entity{};                        // 当前实体（绘制器内部按实体重置输入缓冲）
    const gs::Transform* transform = nullptr; // 当前实体 Transform（只读；提示文案判断用）
    gs::Scene* scene = nullptr;               // 当前场景（UIRoot.targetCamera 解析/显示）
    EntityId selectedEntity{};                // 当前选中实体（「使用所选」按钮读它）
};

// 组件类型名 → 属性绘制函数：Inspector 的插件点。
// 新增组件 = 组件类 + SceneSerializer::Register<T>() + 这里 RegisterDrawer<NewComponent>() 一行，
// Inspector 不用改。
//
// 与方案书草案的差异：PropertyDrawFn 用 std::function 而不是裸函数指针——
// RegisterDrawer<T> 要把调用方的绘制器捕获进"先 dynamic_cast 再转发"的包装里，
// 裸函数指针做不到无捕获转发。Inspector 每帧只调几次，开销可忽略。
class PropertyRegistry {
public:
    using PropertyDrawFn =
        std::function<void(gs::Component& component, PropertyMode mode, PropertyDrawContext& ctx)>;

    // 组件类型名 → 类型擦除的移除函数（M3.4）。
    // Entity::Remove<T>() 是模板，按运行时类型名移除在引擎侧没有对应接口；
    // 这里用编辑器自备的"类型名 → RemoveFn(Entity&)"桥把 dynamic_cast 与模板实例化
    // 收敛在 RegisterRemove<T>() 一行，**不改 Entity.h**（符合最小改动引擎原则）。
    using RemoveComponentFn = std::function<void(gs::Entity& entity)>;

    static PropertyRegistry& Get();

    void Register(std::string_view typeName, PropertyDrawFn fn);

    // 类型安全的注册入口：绘制器只面对具体类型 T，dynamic_cast 收敛在这里。
    template <class T, class Fn>
    void RegisterDrawer(std::string_view typeName, Fn&& fn) {
        Register(typeName,
                 [draw = std::forward<Fn>(fn)](gs::Component& component, PropertyMode mode,
                                               PropertyDrawContext& ctx) {
                     if (auto* typed = dynamic_cast<T*>(&component)) {
                         draw(*typed, mode, ctx);
                     }
                 });
    }

    void RegisterRemove(std::string_view typeName, RemoveComponentFn fn);

    template <class T>
    void RegisterRemove(std::string_view typeName) {
        RegisterRemove(typeName, [](gs::Entity& entity) { entity.Remove<T>(); });
    }

    // 按类型名移除实体上的组件（走 Remove<T>，触发 OnDetach）。类型未注册移除桥返回 false。
    bool RemoveComponent(gs::Entity& entity, std::string_view typeName) const;
    [[nodiscard]] bool HasRemover(std::string_view typeName) const;

    // 返回 false 表示该类型没有注册绘制器（Inspector 走 JSON 只读兜底）。
    // ReadOnly 时统一包一层 ImGui::BeginDisabled / EndDisabled。
    bool Draw(gs::Component& component, PropertyMode mode, PropertyDrawContext& drawContext) const;

    [[nodiscard]] bool Has(std::string_view typeName) const;

    // 注册内置组件（SpriteRenderer / MeshRenderer / BoxCollider / CameraTarget / Animator）
    // 的绘制器与移除桥。
    // 显式调用一次（EditorLayer::OnAttach），避免静态初始化顺序问题；重复调用无副作用。
    static void RegisterBuiltinDrawers();

private:
    std::unordered_map<std::string, PropertyDrawFn> m_Drawers;
    std::unordered_map<std::string, RemoveComponentFn> m_Removers;
};

} // namespace gs::editor
