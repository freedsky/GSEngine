#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "framework/Component.h"
#include "scripting/IScriptHost.h"

namespace gs {

class Entity;

// ---- ScriptComponent --------------------------------------------------------
// 脚本层唯一进入 Entity 的 C++ 组件（一个脚本类 = 一个实例）。
// TypeName() 返回脚本类名：判重 / Has(name) / 序列化 "type" 分发全部自动成立。
// 运行期字段真相在托管侧；这里只保存惰性 JSON 快照与宿主发还的实例句柄。
class ScriptComponent final : public Component {
public:
    ScriptComponent() = default;
    explicit ScriptComponent(std::string scriptName) : m_ScriptName(std::move(scriptName)) {}

    [[nodiscard]] std::string_view TypeName() const noexcept override;

    // 组件从实体移除/场景清空时：通知 ScriptSystem 补发 OnDisable/OnDestroy 并销毁实例。
    void OnDetach() override;

    // 每帧驱动由 ScriptSystem::OnSceneUpdate 统一结算（S2 起单次 Tick 跨界），
    // 组件自身不再单独转发 Update。

    // 写出 {"enabled":..., "fields":{...}, "script":"<类名>"}；"type" 由序列化层加。
    void ToJson(nlohmann::json& out) const override;

    // "script" 必须存在、为字符串且非空，否则返回 false（走序列化层"跳过并警告"轨道）。
    bool FromJson(const nlohmann::json& in) override;

    // 按脚本类名注册序列化工厂（幂等）。场景加载按 "type"=脚本类名查注册表，
    // 因此每个将被加载的脚本类名都必须先经此登记（S4 宿主扫描后调用）。
    // 类名与内置/已注册组件 TypeName 冲突时拒绝注册并记 ERROR，返回 false（S4.3）。
    static bool RegisterSerializationType(std::string_view scriptName);
    [[nodiscard]] static bool IsScriptRejected(std::string_view scriptName);
    [[nodiscard]] static std::vector<std::string> RegisteredScriptNames();

    [[nodiscard]] const std::string& ScriptName() const noexcept { return m_ScriptName; }
    void SetScriptName(std::string name) { m_ScriptName = std::move(name); }

    [[nodiscard]] bool Enabled() const noexcept { return m_Enabled; }
    void SetEnabled(bool enabled) noexcept { m_Enabled = enabled; }

    [[nodiscard]] const nlohmann::json& Fields() const noexcept { return m_Fields; }
    void SetFields(nlohmann::json fields) { m_Fields = std::move(fields); }

    [[nodiscard]] ScriptInstanceHandle InstanceHandle() const noexcept { return m_InstanceHandle; }
    void SetInstanceHandle(ScriptInstanceHandle handle) noexcept { m_InstanceHandle = handle; }

    // S4.5：脚本类被删除/改名后实例创建失败 → 置位供 Inspector 红条提示；JSON 块保留不丢数据。
    [[nodiscard]] bool ClassMissing() const noexcept { return m_ClassMissing; }
    void SetClassMissing(bool missing) noexcept { m_ClassMissing = missing; }

private:
    std::string m_ScriptName;
    bool m_Enabled = true;
    nlohmann::json m_Fields = nlohmann::json::object();
    ScriptInstanceHandle m_InstanceHandle = 0;
    bool m_ClassMissing = false;
};

} // namespace gs
