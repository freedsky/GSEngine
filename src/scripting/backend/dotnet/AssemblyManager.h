#pragma once

#include <string>
#include <vector>

#include "scripting/backend/dotnet/Marshaling.h"

namespace gs {

// ---- AssemblyManager --------------------------------------------------------
// 脚本程序集（可回收装载上下文）的装载/卸载/类型扫描。
// 实际 ALC 与类型表在托管侧 RuntimeBootstrap；这里负责调用入口、收集类名、日志。
class AssemblyManager {
public:
    explicit AssemblyManager(ManagedEntryPoints& api) : m_Api(api) {}

    [[nodiscard]] bool Load(const std::string& assemblyPath);
    [[nodiscard]] bool Unload();
    [[nodiscard]] bool IsLoaded() const noexcept { return m_Loaded; }
    [[nodiscard]] const std::vector<std::string>& TypeNames() const noexcept { return m_TypeNames; }
    [[nodiscard]] bool IsAssemblyAlive();

private:
    ManagedEntryPoints& m_Api;
    std::vector<std::string> m_TypeNames;
    bool m_Loaded = false;
};

} // namespace gs
