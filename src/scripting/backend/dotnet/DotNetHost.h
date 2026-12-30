#pragma once

#include <memory>
#include <string>
#include <vector>

#include "scripting/IScriptHost.h"
#include "scripting/backend/dotnet/AssemblyManager.h"
#include "scripting/backend/dotnet/Marshaling.h"

namespace gs {

// ---- DotNetHost -------------------------------------------------------------
// 宿主抽象 IScriptHost 的 .NET 实现（hostfxr 进程内托管 CoreCLR + collectible ALC）。
// hostfxr 相关类型全部收在 .cpp 的 Impl 中，本头文件不暴露任何运行时头。
class DotNetHost final : public IScriptHost {
public:
    DotNetHost();
    ~DotNetHost() override;

    [[nodiscard]] bool Initialize() override;
    void Shutdown() override;

    [[nodiscard]] std::vector<std::string> ScanTypes() override;
    [[nodiscard]] int GetExecutionOrder(const std::string& scriptName) override;
    [[nodiscard]] std::vector<ScriptFieldInfo> GetFieldSchema(
        const std::string& scriptName) override;
    [[nodiscard]] ScriptInstanceHandle CreateInstance(const std::string& scriptName,
                                                      const std::string& jsonBlock,
                                                      EntityId entity, int executionOrder,
                                                      int entityOrder,
                                                      int componentOrder) override;
    void InvokeLifecycle(ScriptInstanceHandle handle, ScriptLifecycle phase,
                         float deltaSeconds) override;
    void Tick(float deltaSeconds) override;
    void LateUpdate(float deltaSeconds) override;
    void Settle() override;
    void SetInstanceActive(ScriptInstanceHandle handle, bool active) override;
    [[nodiscard]] std::string ExportJson(ScriptInstanceHandle handle) override;
    bool SetFields(ScriptInstanceHandle handle, const std::string& jsonFields) override;
    void DestroyInstance(ScriptInstanceHandle handle) override;

    // ---- S2 宿主扩展（编辑器/自测用；S4 由项目脚本目录驱动）----
    [[nodiscard]] bool LoadScriptAssembly(const std::string& assemblyPath) override;
    [[nodiscard]] bool UnloadScriptAssembly() override;
    [[nodiscard]] bool IsScriptAssemblyAlive() override;
    [[nodiscard]] usize InstanceCount() const noexcept override { return m_Handles.Size(); }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_Initialized; }
    [[nodiscard]] const std::string& LastError() const noexcept { return m_LastError; }

private:
    struct Impl;

    std::unique_ptr<Impl> m_Impl;
    ManagedEntryPoints m_Api;
    std::unique_ptr<AssemblyManager> m_Assembly;
    ScriptHandleTable m_Handles;
    bool m_Initialized = false;
    std::string m_LastError;
};

} // namespace gs
