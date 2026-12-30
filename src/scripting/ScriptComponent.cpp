#include "scripting/ScriptComponent.h"

#include <algorithm>
#include <memory>
#include <unordered_set>

#include "core/Log.h"
#include "framework/SceneSerializer.h"
#include "scripting/ScriptSystem.h"

namespace gs {
namespace {

std::unordered_set<std::string>& ScriptTypes() {
    static std::unordered_set<std::string> s_Types;
    return s_Types;
}

std::unordered_set<std::string>& RejectedScripts() {
    static std::unordered_set<std::string> s_Rejected;
    return s_Rejected;
}

} // namespace

std::string_view ScriptComponent::TypeName() const noexcept {
    // 未命名占位（编辑期新挂载尚未选脚本类）：用固定名，避免写出空 type。
    return m_ScriptName.empty() ? std::string_view{"ScriptComponent"}
                                : std::string_view{m_ScriptName};
}

void ScriptComponent::OnDetach() {
    ScriptSystem::Instance().OnComponentDetached(*this);
}

void ScriptComponent::ToJson(nlohmann::json& out) const {
    out["script"] = m_ScriptName;
    out["enabled"] = m_Enabled;
    out["fields"] = m_Fields;
}

bool ScriptComponent::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    const auto scriptIt = in.find("script");
    if (scriptIt == in.end() || !scriptIt->is_string()) {
        return false;
    }
    const std::string scriptName = scriptIt->get<std::string>();
    if (scriptName.empty()) {
        return false; // 半挂载占位不可从存档恢复（见方案 §6）
    }
    m_ScriptName = scriptName;

    const auto enabledIt = in.find("enabled");
    m_Enabled = (enabledIt != in.end() && enabledIt->is_boolean()) ? enabledIt->get<bool>()
                                                                    : true;

    m_Fields = nlohmann::json::object();
    const auto fieldsIt = in.find("fields");
    if (fieldsIt != in.end() && fieldsIt->is_object()) {
        m_Fields = *fieldsIt;
    }
    m_InstanceHandle = 0;
    m_ClassMissing = false;
    return true;
}

bool ScriptComponent::RegisterSerializationType(std::string_view scriptName) {
    if (scriptName.empty()) {
        return false;
    }
    std::string name{scriptName};
    SceneSerializer::RegisterBuiltinComponents();
    if (RejectedScripts().contains(name)) {
        return false;
    }
    if (SceneSerializer::HasComponentType(name) && !ScriptTypes().contains(name)) {
        RejectedScripts().insert(name);
        GS_LOG_ERROR("脚本: 类名 '{}' 与内置/已注册组件类型冲突，拒绝加载该类", name);
        return false;
    }
    ScriptTypes().insert(name);
    SceneSerializer::Register(name, [name] { return std::make_unique<ScriptComponent>(name); });
    return true;
}

bool ScriptComponent::IsScriptRejected(std::string_view scriptName) {
    return RejectedScripts().contains(std::string{scriptName});
}

std::vector<std::string> ScriptComponent::RegisteredScriptNames() {
    std::vector<std::string> names(ScriptTypes().begin(), ScriptTypes().end());
    std::sort(names.begin(), names.end());
    return names;
}

} // namespace gs
