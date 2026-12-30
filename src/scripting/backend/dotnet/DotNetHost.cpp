#include "scripting/backend/dotnet/DotNetHost.h"

#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "platform/FileSystem.h"
#include "scripting/ScriptComponent.h"
#include "scripting/backend/dotnet/coreclr_delegates.h"
#include "scripting/backend/dotnet/hostfxr.h"
#include "scripting/gs_script_api.h"

namespace gs {
namespace {

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                           nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), length);
    return wide;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length,
                        nullptr, nullptr);
    return utf8;
}

std::string GetEnvUtf8(const char* name) {
    const std::wstring wideName = Utf8ToWide(name);
    const DWORD length = GetEnvironmentVariableW(wideName.c_str(), nullptr, 0);
    if (length == 0) {
        return {};
    }
    std::wstring value(static_cast<std::size_t>(length), L'\0');
    const DWORD written = GetEnvironmentVariableW(wideName.c_str(), value.data(), length);
    if (written == 0 || written >= length) {
        return {};
    }
    value.resize(written);
    return WideToUtf8(value);
}

std::string NormalizeSlashes(std::string path) {
    for (char& ch : path) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    while (path.size() > 3 && path.back() == '/') {
        path.pop_back();
    }
    return path;
}

std::string ExePathUtf8() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                                static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return NormalizeSlashes(WideToUtf8(buffer));
}

std::string ExeDirectoryUtf8() {
    const std::string exePath = ExePathUtf8();
    const std::size_t slash = exePath.find_last_of('/');
    return slash == std::string::npos ? std::string{} : exePath.substr(0, slash);
}

std::string CurrentDirectoryUtf8() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetCurrentDirectoryW(static_cast<DWORD>(buffer.size()), buffer.data());
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(length + 1);
    }
    return NormalizeSlashes(WideToUtf8(buffer));
}

std::string JoinPath(const std::string& left, const std::string& right) {
    if (left.empty()) {
        return NormalizeSlashes(right);
    }
    if (right.empty()) {
        return NormalizeSlashes(left);
    }
    std::string result = left;
    if (result.back() != '/') {
        result.push_back('/');
    }
    result += right;
    return NormalizeSlashes(std::move(result));
}

bool IsAbsolutePath(const std::string& path) {
    if (path.size() >= 2 && path[1] == ':') {
        return true;
    }
    return !path.empty() && (path[0] == '/' || path[0] == '\\');
}

std::string MakeAbsolutePath(const std::string& path) {
    if (path.empty() || IsAbsolutePath(path)) {
        return NormalizeSlashes(path);
    }
    return JoinPath(CurrentDirectoryUtf8(), path);
}

bool ParseVersion(const std::string& text, std::vector<int>& parts) {
    parts.clear();
    int value = 0;
    bool hasDigit = false;
    for (char ch : text) {
        if (ch >= '0' && ch <= '9') {
            value = value * 10 + (ch - '0');
            hasDigit = true;
        } else if (ch == '.') {
            if (!hasDigit) {
                return false;
            }
            parts.push_back(value);
            value = 0;
            hasDigit = false;
        } else {
            return false;
        }
    }
    if (!hasDigit) {
        return false;
    }
    parts.push_back(value);
    return !parts.empty();
}

bool VersionGreater(const std::vector<int>& lhs, const std::vector<int>& rhs) {
    const std::size_t count = lhs.size() > rhs.size() ? lhs.size() : rhs.size();
    for (std::size_t i = 0; i < count; ++i) {
        const int a = i < lhs.size() ? lhs[i] : 0;
        const int b = i < rhs.size() ? rhs[i] : 0;
        if (a != b) {
            return a > b;
        }
    }
    return false;
}

std::string FindHostFxrPath(const std::string& dotnetRoot) {
    const std::string fxrRoot = JoinPath(dotnetRoot, "host/fxr");
    const auto entries = FileSystem::ListDirectory(fxrRoot);
    if (!entries.has_value()) {
        return {};
    }
    std::string bestVersion;
    std::vector<int> bestParts;
    std::string bestPath;
    for (const auto& entry : *entries) {
        if (!entry.isDirectory) {
            continue;
        }
        const std::string candidate = JoinPath(JoinPath(fxrRoot, entry.name), "hostfxr.dll");
        if (!FileSystem::Exists(candidate)) {
            continue;
        }
        std::vector<int> parts;
        if (!ParseVersion(entry.name, parts)) {
            continue;
        }
        if (bestPath.empty() || VersionGreater(parts, bestParts)) {
            bestVersion = entry.name;
            bestParts = parts;
            bestPath = candidate;
        }
    }
    return bestPath;
}

std::string FindDotNetRoot() {
    std::vector<std::string> candidates;
    const std::string envRoot = GetEnvUtf8("GS_DOTNET_ROOT");
    if (!envRoot.empty()) {
        candidates.emplace_back(NormalizeSlashes(envRoot));
    }
    const std::string exeDir = ExeDirectoryUtf8();
    const std::string cwd = CurrentDirectoryUtf8();
    candidates.push_back(JoinPath(exeDir, "dotnet"));
    // 从 exe 目录与工作目录逐级向上找项目本地 .dotnet（编辑器/模板工程共用）。
    for (const std::string& base : {exeDir, cwd}) {
        std::string dir = base;
        for (int depth = 0; depth < 5 && !dir.empty(); ++depth) {
            candidates.push_back(JoinPath(dir, ".dotnet"));
            const std::size_t slash = dir.find_last_of('/');
            if (slash == std::string::npos || slash == 0) {
                break;
            }
            dir.resize(slash);
        }
    }
    candidates.emplace_back("C:/Program Files/dotnet");

    for (const std::string& root : candidates) {
        if (root.empty()) {
            continue;
        }
        if (!FindHostFxrPath(root).empty()) {
            return root;
        }
    }
    return {};
}

std::string FindRuntimeConfig(const std::string& exeDir) {
    const std::string envConfig = GetEnvUtf8("GS_SCRIPT_RUNTIME_CONFIG");
    if (!envConfig.empty()) {
        const std::string path = MakeAbsolutePath(envConfig);
        if (FileSystem::Exists(path)) {
            return path;
        }
    }
    const std::string exeCandidate = JoinPath(exeDir, "gsscript.runtimeconfig.json");
    if (FileSystem::Exists(exeCandidate)) {
        return exeCandidate;
    }
    const std::string assetCandidate = AssetPaths::PathOf("scripting/gsscript.runtimeconfig.json");
    if (!assetCandidate.empty() && FileSystem::Exists(assetCandidate)) {
        return assetCandidate;
    }
    return {};
}

std::string FindManagedAssembly(const std::string& exeDir) {
    const std::string envDir = GetEnvUtf8("GS_SCRIPT_MANAGED_DIR");
    if (!envDir.empty()) {
        const std::string candidate = JoinPath(MakeAbsolutePath(envDir), "GsScripting.dll");
        if (FileSystem::Exists(candidate)) {
            return candidate;
        }
    }
    const std::string exeCandidate = JoinPath(exeDir, "GsScripting.dll");
    if (FileSystem::Exists(exeCandidate)) {
        return exeCandidate;
    }
    const std::string assetCandidate = AssetPaths::PathOf("scripting/GsScripting.dll");
    if (!assetCandidate.empty() && FileSystem::Exists(assetCandidate)) {
        return assetCandidate;
    }
    return {};
}

void HOSTFXR_CALLTYPE HostFxrErrorWriter(const char_t* message) {
    if (message == nullptr) {
        return;
    }
    GS_LOG_ERROR("hostfxr: {}", WideToUtf8(message));
}

template <class Fn>
bool ResolveManagedEntry(load_assembly_and_get_function_pointer_fn loadFn,
                         const wchar_t* assemblyPath, const wchar_t* typeName,
                         const wchar_t* methodName, Fn& out) {
    void* fn = nullptr;
    const int rc = loadFn(assemblyPath, typeName, methodName, UNMANAGEDCALLERSONLY_METHOD, nullptr,
                          &fn);
    if (rc != 0 || fn == nullptr) {
        GS_LOG_ERROR("脚本: 解析托管入口 {} 失败（错误码 0x{:08X}）", WideToUtf8(methodName),
                     static_cast<unsigned int>(rc));
        return false;
    }
    out = reinterpret_cast<Fn>(fn);
    return true;
}

u64 PackEntityId(EntityId id) noexcept {
    return (static_cast<u64>(id.index) << 32) | static_cast<u64>(id.generation);
}

} // namespace

struct DotNetHost::Impl {
    HMODULE hostfxrModule = nullptr;
    hostfxr_initialize_for_runtime_config_fn initForConfig = nullptr;
    hostfxr_get_runtime_delegate_fn getRuntimeDelegate = nullptr;
    hostfxr_close_fn closeFn = nullptr;
    hostfxr_set_error_writer_fn setErrorWriter = nullptr;
    hostfxr_handle context = nullptr;
    load_assembly_and_get_function_pointer_fn loadAssemblyAndGetFn = nullptr;
    std::string dotnetRoot;
    std::string hostfxrPath;
    std::string runtimeConfigPath;
    std::string managedAssemblyPath;
};

DotNetHost::DotNetHost() : m_Impl(std::make_unique<Impl>()) {}

DotNetHost::~DotNetHost() {
    if (m_Initialized) {
        Shutdown();
    }
}

bool DotNetHost::Initialize() {
    if (m_Initialized) {
        return true;
    }
    m_LastError.clear();

    const std::string dotnetRoot = FindDotNetRoot();
    if (dotnetRoot.empty()) {
        m_LastError = "未找到 .NET 运行时（host/fxr/hostfxr.dll）";
        GS_LOG_ERROR("脚本: {}", m_LastError);
        return false;
    }
    m_Impl->dotnetRoot = dotnetRoot;
    m_Impl->hostfxrPath = FindHostFxrPath(dotnetRoot);

    m_Impl->hostfxrModule = LoadLibraryW(Utf8ToWide(m_Impl->hostfxrPath).c_str());
    if (m_Impl->hostfxrModule == nullptr) {
        m_LastError = "加载 hostfxr.dll 失败: " + m_Impl->hostfxrPath;
        GS_LOG_ERROR("脚本: {}（GetLastError={}）", m_LastError, GetLastError());
        return false;
    }

    m_Impl->initForConfig = reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(
        reinterpret_cast<void*>(GetProcAddress(m_Impl->hostfxrModule,
                                               "hostfxr_initialize_for_runtime_config")));
    m_Impl->getRuntimeDelegate = reinterpret_cast<hostfxr_get_runtime_delegate_fn>(
        reinterpret_cast<void*>(GetProcAddress(m_Impl->hostfxrModule,
                                               "hostfxr_get_runtime_delegate")));
    m_Impl->closeFn = reinterpret_cast<hostfxr_close_fn>(
        reinterpret_cast<void*>(GetProcAddress(m_Impl->hostfxrModule, "hostfxr_close")));
    m_Impl->setErrorWriter = reinterpret_cast<hostfxr_set_error_writer_fn>(
        reinterpret_cast<void*>(GetProcAddress(m_Impl->hostfxrModule, "hostfxr_set_error_writer")));
    if (m_Impl->initForConfig == nullptr || m_Impl->getRuntimeDelegate == nullptr ||
        m_Impl->closeFn == nullptr) {
        m_LastError = "hostfxr.dll 缺少必需导出函数";
        GS_LOG_ERROR("脚本: {}", m_LastError);
        return false;
    }
    if (m_Impl->setErrorWriter != nullptr) {
        m_Impl->setErrorWriter(&HostFxrErrorWriter);
    }

    const std::string exeDir = ExeDirectoryUtf8();
    m_Impl->runtimeConfigPath = FindRuntimeConfig(exeDir);
    if (m_Impl->runtimeConfigPath.empty()) {
        m_LastError = "未找到 gsscript.runtimeconfig.json";
        GS_LOG_ERROR("脚本: {}", m_LastError);
        return false;
    }

    // 不传 hostfxr_initialize_parameters：hostfxr 按自身模块路径定位 dotnet_root，
    // 避免宿主自填 host_path 的路径格式差异导致 APP_CONTEXT_BASE_DIRECTORY 为空。
    const std::wstring runtimeConfigWide = Utf8ToWide(m_Impl->runtimeConfigPath);
    hostfxr_handle context = nullptr;
    const int initRc = m_Impl->initForConfig(runtimeConfigWide.c_str(), nullptr, &context);
    if (initRc < 0 || context == nullptr) {
        m_LastError = "hostfxr 初始化失败";
        GS_LOG_ERROR("脚本: {}（错误码 0x{:08X}，runtimeconfig={}）", m_LastError,
                     static_cast<unsigned int>(initRc), m_Impl->runtimeConfigPath);
        return false;
    }
    m_Impl->context = context;

    void* loadPtr = nullptr;
    const int delegateRc =
        m_Impl->getRuntimeDelegate(context, hdt_load_assembly_and_get_function_pointer, &loadPtr);
    if (delegateRc != 0 || loadPtr == nullptr) {
        m_LastError = "获取 load_assembly_and_get_function_pointer 委托失败";
        GS_LOG_ERROR("脚本: {}（错误码 0x{:08X}）", m_LastError,
                     static_cast<unsigned int>(delegateRc));
        return false;
    }
    m_Impl->loadAssemblyAndGetFn =
        reinterpret_cast<load_assembly_and_get_function_pointer_fn>(loadPtr);

    m_Impl->managedAssemblyPath = FindManagedAssembly(exeDir);
    if (m_Impl->managedAssemblyPath.empty()) {
        m_LastError = "未找到 GsScripting.dll";
        GS_LOG_ERROR("脚本: {}", m_LastError);
        return false;
    }

    const std::wstring assemblyWide = Utf8ToWide(m_Impl->managedAssemblyPath);
    constexpr const wchar_t* kTypeName = L"GsScripting.RuntimeBootstrap, GsScripting";
    load_assembly_and_get_function_pointer_fn loadFn = m_Impl->loadAssemblyAndGetFn;
    bool resolved = true;
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName, L"GsRuntime_Init",
                                    m_Api.Init);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName, L"GsRuntime_Shutdown",
                                    m_Api.Shutdown);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_LoadAssembly", m_Api.LoadAssembly);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_UnloadAssembly", m_Api.UnloadAssembly);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_GetTypeCount", m_Api.GetTypeCount);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_GetTypeName", m_Api.GetTypeName);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_GetExecutionOrder", m_Api.GetExecutionOrder);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_GetFieldSchema", m_Api.GetFieldSchema);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_SetFields", m_Api.SetFields);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_CreateInstance", m_Api.CreateInstance);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_InvokeLifecycle", m_Api.InvokeLifecycle);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName, L"GsRuntime_Tick",
                                    m_Api.Tick);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_LateUpdate", m_Api.LateUpdate);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName, L"GsRuntime_Settle",
                                    m_Api.Settle);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_SetInstanceActive", m_Api.SetInstanceActive);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_ExportJson", m_Api.ExportJson);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_DestroyInstance", m_Api.DestroyInstance);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_GetInstanceCount", m_Api.GetInstanceCount);
    resolved &= ResolveManagedEntry(loadFn, assemblyWide.c_str(), kTypeName,
                                    L"GsRuntime_IsAssemblyAlive", m_Api.IsAssemblyAlive);
    if (!resolved || !m_Api.Complete()) {
        m_LastError = "托管入口解析不完整";
        GS_LOG_ERROR("脚本: {}", m_LastError);
        return false;
    }

    const int tableRc = m_Api.Init(GsScriptApiGetTable(), nullptr);
    if (tableRc != 0) {
        m_LastError = "GsRuntime_Init 失败（函数表版本/尺寸校验未通过或托管异常）";
        GS_LOG_ERROR("脚本: {}（错误码 {}）", m_LastError, tableRc);
        return false;
    }

    m_Assembly = std::make_unique<AssemblyManager>(m_Api);
    m_Initialized = true;
    GS_LOG_INFO("脚本: .NET 宿主已初始化（dotnet_root={}，runtimeconfig={}）", dotnetRoot,
                m_Impl->runtimeConfigPath);

    // 可选自动装载：GS_SCRIPT_ASSEMBLY 环境变量优先，其次 exe 同目录 Scripts.dll。
    const std::string envAssembly = GetEnvUtf8("GS_SCRIPT_ASSEMBLY");
    if (!envAssembly.empty()) {
        if (!LoadScriptAssembly(envAssembly)) {
            GS_LOG_ERROR("脚本: 环境变量 GS_SCRIPT_ASSEMBLY 指定的程序集装载失败: {}", envAssembly);
        }
    } else {
        const std::string defaultAssembly = JoinPath(exeDir, "Scripts.dll");
        if (FileSystem::Exists(defaultAssembly)) {
            (void)LoadScriptAssembly(defaultAssembly);
        }
    }
    return true;
}

void DotNetHost::Shutdown() {
    if (!m_Initialized) {
        return;
    }
    m_Handles.ForEach([this](void* gcHandle) {
        if (m_Api.DestroyInstance != nullptr) {
            m_Api.DestroyInstance(gcHandle);
        }
    });
    m_Handles.Clear();
    if (m_Assembly != nullptr) {
        if (m_Assembly->IsLoaded()) {
            (void)m_Assembly->Unload();
        }
        m_Assembly.reset();
    }
    if (m_Api.Shutdown != nullptr) {
        m_Api.Shutdown();
    }
    if (m_Impl != nullptr && m_Impl->closeFn != nullptr && m_Impl->context != nullptr) {
        m_Impl->closeFn(m_Impl->context);
        m_Impl->context = nullptr;
    }
    m_Api = ManagedEntryPoints{};
    m_Initialized = false;
    GS_LOG_INFO("脚本: .NET 宿主已关闭");
}

bool DotNetHost::LoadScriptAssembly(const std::string& assemblyPath) {
    if (!m_Initialized || m_Assembly == nullptr) {
        m_LastError = "脚本宿主未初始化";
        GS_LOG_ERROR("脚本: {}", m_LastError);
        return false;
    }
    const std::string absolutePath = MakeAbsolutePath(assemblyPath);
    if (!FileSystem::Exists(absolutePath)) {
        m_LastError = "脚本程序集不存在: " + absolutePath;
        GS_LOG_ERROR("脚本: {}", m_LastError);
        return false;
    }
    m_Handles.ForEach([this](void* gcHandle) { m_Api.DestroyInstance(gcHandle); });
    m_Handles.Clear();
    if (m_Assembly->IsLoaded()) {
        (void)m_Assembly->Unload();
    }
    if (!m_Assembly->Load(absolutePath)) {
        m_LastError = "脚本程序集装载失败: " + absolutePath;
        return false;
    }
    // 动态登记序列化工厂（type = 脚本类名），使场景加载能识别脚本组件。
    for (const std::string& typeName : m_Assembly->TypeNames()) {
        ScriptComponent::RegisterSerializationType(typeName);
    }
    return true;
}

bool DotNetHost::UnloadScriptAssembly() {
    if (!m_Initialized || m_Assembly == nullptr) {
        return false;
    }
    m_Handles.ForEach([this](void* gcHandle) { m_Api.DestroyInstance(gcHandle); });
    m_Handles.Clear();
    return m_Assembly->Unload();
}

std::vector<std::string> DotNetHost::ScanTypes() {
    if (m_Assembly == nullptr) {
        return {};
    }
    return m_Assembly->TypeNames();
}

int DotNetHost::GetExecutionOrder(const std::string& scriptName) {
    if (!m_Initialized || m_Api.GetExecutionOrder == nullptr) {
        return 0;
    }
    return m_Api.GetExecutionOrder(scriptName.c_str());
}

std::vector<ScriptFieldInfo> DotNetHost::GetFieldSchema(const std::string& scriptName) {
    std::vector<ScriptFieldInfo> schema;
    if (!m_Initialized || m_Api.GetFieldSchema == nullptr || scriptName.empty()) {
        return schema;
    }
    const std::string jsonText = CopyUtf8(m_Api.GetFieldSchema(scriptName.c_str()));
    if (jsonText.empty()) {
        return schema;
    }
    try {
        const nlohmann::json parsed = nlohmann::json::parse(jsonText);
        if (!parsed.is_array()) {
            return schema;
        }
        for (const auto& item : parsed) {
            if (!item.is_object() || !item.contains("name") || !item.contains("type")) {
                continue;
            }
            ScriptFieldInfo info;
            info.name = item["name"].get<std::string>();
            info.type = item["type"].get<std::string>();
            if (item.contains("enumNames") && item["enumNames"].is_array()) {
                for (const auto& n : item["enumNames"]) {
                    info.enumNames.push_back(n.get<std::string>());
                }
            }
            if (item.contains("enumValues") && item["enumValues"].is_array()) {
                for (const auto& v : item["enumValues"]) {
                    info.enumValues.push_back(v.get<int>());
                }
            }
            schema.push_back(std::move(info));
        }
    } catch (const std::exception&) {
        GS_LOG_WARN("脚本: 字段元数据解析失败（脚本 '{}'）", scriptName);
    }
    return schema;
}

ScriptInstanceHandle DotNetHost::CreateInstance(const std::string& scriptName,
                                                const std::string& jsonBlock, EntityId entity,
                                                int executionOrder, int entityOrder,
                                                int componentOrder) {
    if (!m_Initialized || m_Api.CreateInstance == nullptr) {
        return 0;
    }
    void* gcHandle = m_Api.CreateInstance(scriptName.c_str(), jsonBlock.c_str(), PackEntityId(entity),
                                          executionOrder, entityOrder, componentOrder);
    if (gcHandle == nullptr) {
        GS_LOG_WARN("脚本: 创建实例失败（脚本类 '{}' 未找到或构造异常）", scriptName);
        return 0;
    }
    return m_Handles.Add(gcHandle);
}

void DotNetHost::InvokeLifecycle(ScriptInstanceHandle handle, ScriptLifecycle phase,
                                 float deltaSeconds) {
    if (!m_Initialized || m_Api.InvokeLifecycle == nullptr) {
        return;
    }
    void* gcHandle = m_Handles.Resolve(handle);
    if (gcHandle == nullptr) {
        return;
    }
    m_Api.InvokeLifecycle(gcHandle, static_cast<int>(phase), deltaSeconds);
}

void DotNetHost::Tick(float deltaSeconds) {
    if (!m_Initialized || m_Api.Tick == nullptr) {
        return;
    }
    m_Api.Tick(deltaSeconds);
}

void DotNetHost::LateUpdate(float deltaSeconds) {
    if (!m_Initialized || m_Api.LateUpdate == nullptr) {
        return;
    }
    m_Api.LateUpdate(deltaSeconds);
}

void DotNetHost::Settle() {
    if (!m_Initialized || m_Api.Settle == nullptr) {
        return;
    }
    m_Api.Settle();
}

void DotNetHost::SetInstanceActive(ScriptInstanceHandle handle, bool active) {
    if (!m_Initialized || m_Api.SetInstanceActive == nullptr) {
        return;
    }
    void* gcHandle = m_Handles.Resolve(handle);
    if (gcHandle == nullptr) {
        return;
    }
    m_Api.SetInstanceActive(gcHandle, active ? 1 : 0);
}

bool DotNetHost::SetFields(ScriptInstanceHandle handle, const std::string& jsonFields) {
    if (!m_Initialized || m_Api.SetFields == nullptr || handle == 0) {
        return false;
    }
    void* gcHandle = m_Handles.Resolve(handle);
    if (gcHandle == nullptr) {
        return false;
    }
    return m_Api.SetFields(gcHandle, jsonFields.c_str()) != 0;
}

std::string DotNetHost::ExportJson(ScriptInstanceHandle handle) {
    if (!m_Initialized || m_Api.ExportJson == nullptr) {
        return "{}";
    }
    void* gcHandle = m_Handles.Resolve(handle);
    if (gcHandle == nullptr) {
        return "{}";
    }
    const std::string json = CopyUtf8(m_Api.ExportJson(gcHandle));
    return json.empty() ? std::string{"{}"} : json;
}

void DotNetHost::DestroyInstance(ScriptInstanceHandle handle) {
    if (!m_Initialized || m_Api.DestroyInstance == nullptr) {
        return;
    }
    void* gcHandle = m_Handles.Remove(handle);
    if (gcHandle == nullptr) {
        return;
    }
    m_Api.DestroyInstance(gcHandle);
}

bool DotNetHost::IsScriptAssemblyAlive() {
    return m_Assembly != nullptr && m_Assembly->IsAssemblyAlive();
}

} // namespace gs
