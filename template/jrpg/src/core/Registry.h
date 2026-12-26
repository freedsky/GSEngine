#pragma once

// 轻量类型工厂注册表：按字符串键注册/创建「接口 + 策略参数」的工厂。
//
// 用途（F1）：回合调度器（ATBGauge / SpeedOrder / TimelineATC）、伤害结算阶段、事件 op、
// 条件求值器、敌人 AI 策略……都通过注册表在 GameContext 初始化期集中登记，
// 不在引擎/框架里堆 if-else 枚举，也不做全局自注册对象。
//
// 约定：
//   - 键非空、工厂函数非空；重复键默认拒绝（返回 false + error），避免后注册者悄悄覆盖前者；
//   - Keys() 按字典序返回，便于确定性遍历/日志；
//   - 注册/创建只在初始化/加载期使用，不保证线程安全（与 GameContext 同生命周期）。

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace jrpg {

template <typename Interface, typename... Args>
class Registry {
public:
    using Factory = std::function<std::unique_ptr<Interface>(Args...)>;

    bool Register(std::string key, Factory factory, std::string* error = nullptr) {
        if (key.empty()) {
            return Fail(error, "注册键不能为空");
        }
        if (!factory) {
            return Fail(error, "工厂函数为空: " + key);
        }
        if (m_Factories.find(key) != m_Factories.end()) {
            return Fail(error, "注册键重复: " + key);
        }
        m_Factories.emplace(std::move(key), std::move(factory));
        return true;
    }

    // 以 Concrete 构造：能接收 Args... 就用传入参数构造，否则按默认构造创建
    // （例如不带参数的策略类注册进 Registry<Strategy, int>）。
    template <typename Concrete>
    bool Register(std::string key, std::string* error = nullptr) {
        return Register(std::move(key),
                        Factory([](Args... args) -> std::unique_ptr<Interface> {
                            if constexpr (std::is_constructible_v<Concrete, Args...>) {
                                return std::make_unique<Concrete>(std::forward<Args>(args)...);
                            } else {
                                return std::make_unique<Concrete>();
                            }
                        }),
                        error);
    }

    // 找不到 / 工厂执行失败返回 nullptr。
    [[nodiscard]] std::unique_ptr<Interface> Create(std::string_view key, Args... args) const {
        const auto it = m_Factories.find(std::string(key));
        if (it == m_Factories.end() || !it->second) {
            return nullptr;
        }
        return it->second(std::forward<Args>(args)...);
    }

    [[nodiscard]] bool Contains(std::string_view key) const {
        return m_Factories.find(std::string(key)) != m_Factories.end();
    }

    [[nodiscard]] const Factory* Find(std::string_view key) const {
        const auto it = m_Factories.find(std::string(key));
        return it == m_Factories.end() ? nullptr : &it->second;
    }

    [[nodiscard]] std::vector<std::string> Keys() const {
        std::vector<std::string> keys;
        keys.reserve(m_Factories.size());
        for (const auto& [key, factory] : m_Factories) {
            (void)factory;
            keys.push_back(key);
        }
        return keys;
    }

    [[nodiscard]] std::size_t Size() const noexcept { return m_Factories.size(); }
    [[nodiscard]] bool Empty() const noexcept { return m_Factories.empty(); }

    void Clear() noexcept { m_Factories.clear(); }

private:
    static bool Fail(std::string* error, std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    }

    std::map<std::string, Factory, std::less<>> m_Factories;
};

} // namespace jrpg
