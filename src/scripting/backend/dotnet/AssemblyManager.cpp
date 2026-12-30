#include "scripting/backend/dotnet/AssemblyManager.h"

#include "core/Log.h"

namespace gs {

bool AssemblyManager::Load(const std::string& assemblyPath) {
    if (m_Api.LoadAssembly == nullptr) {
        return false;
    }
    const int count = m_Api.LoadAssembly(assemblyPath.c_str());
    if (count < 0) {
        GS_LOG_ERROR("脚本: 装载程序集失败 '{}'（错误码 {}）", assemblyPath, count);
        m_TypeNames.clear();
        m_Loaded = false;
        return false;
    }

    m_TypeNames.clear();
    for (int i = 0; i < count; ++i) {
        const char* name = m_Api.GetTypeName(i);
        if (name != nullptr) {
            m_TypeNames.emplace_back(name);
        }
    }
    m_Loaded = true;
    GS_LOG_INFO("脚本: 已装载程序集 '{}'，脚本类 {} 个", assemblyPath, m_TypeNames.size());
    return true;
}

bool AssemblyManager::Unload() {
    if (m_Api.UnloadAssembly == nullptr) {
        return false;
    }
    const int rc = m_Api.UnloadAssembly();
    m_TypeNames.clear();
    m_Loaded = false;
    if (rc != 0) {
        GS_LOG_ERROR("脚本: 卸载程序集失败（错误码 {}）", rc);
        return false;
    }
    return true;
}

bool AssemblyManager::IsAssemblyAlive() {
    if (m_Api.IsAssemblyAlive == nullptr) {
        return false;
    }
    return m_Api.IsAssemblyAlive() != 0;
}

} // namespace gs
