#include "editor/core/ScriptHotReload.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <system_error>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include "core/Log.h"
#include "framework/Scene.h"
#include "platform/FileSystem.h"
#include "scripting/ScriptSystem.h"

namespace gs::editor {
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

std::string ExeDirectoryUtf8() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    const std::size_t slash = buffer.find_last_of(L"/\\");
    if (slash == std::wstring::npos) {
        return {};
    }
    buffer.resize(slash);
    return WideToUtf8(buffer);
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
    return WideToUtf8(buffer);
}

std::filesystem::path PathFromUtf8(const std::string& utf8) {
    return std::filesystem::path(Utf8ToWide(utf8));
}

std::string PathToUtf8(const std::filesystem::path& path) {
    return WideToUtf8(path.wstring());
}

std::string JoinPath(const std::string& left, const std::string& right) {
    if (left.empty()) {
        return right;
    }
    std::string result = left;
    if (result.back() != '/' && result.back() != '\\') {
        result.push_back('/');
    }
    result += right;
    return result;
}

std::string FindDotnetExe() {
    const std::string env = GetEnvUtf8("GS_DOTNET_EXE");
    if (!env.empty() && FileSystem::Exists(env)) {
        return env;
    }
    const std::string rootEnv = GetEnvUtf8("GS_DOTNET_ROOT");
    if (!rootEnv.empty()) {
        const std::string candidate = JoinPath(rootEnv, "dotnet.exe");
        if (FileSystem::Exists(candidate)) {
            return candidate;
        }
    }
    std::vector<std::string> roots;
    roots.push_back(ExeDirectoryUtf8());
    roots.push_back(CurrentDirectoryUtf8());
    for (std::string dir : roots) {
        for (int depth = 0; depth < 4 && !dir.empty(); ++depth) {
            const std::string candidate = JoinPath(JoinPath(dir, ".dotnet"), "dotnet.exe");
            if (FileSystem::Exists(candidate)) {
                return candidate;
            }
            const std::size_t slash = dir.find_last_of("/\\");
            if (slash == std::string::npos) {
                break;
            }
            dir.resize(slash);
        }
    }
    // 回退 PATH：CreateProcess 会按 PATH 搜索 "dotnet.exe"。
    return "dotnet.exe";
}

bool RunDotnetBuild(const std::string& csproj, const std::string& config,
                    const std::string& logPath, std::string* log) {
    const std::string dotnet = FindDotnetExe();
    const std::string command = "\"" + dotnet + "\" build \"" + csproj + "\" -c " + config +
                                " --nologo -v minimal";
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE logHandle = CreateFileW(Utf8ToWide(logPath).c_str(), GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (logHandle == INVALID_HANDLE_VALUE) {
        if (log != nullptr) {
            *log = "无法创建构建日志文件: " + logPath;
        }
        return false;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = logHandle;
    startup.hStdError = logHandle;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION process{};
    std::wstring commandWide = Utf8ToWide(command);
    const BOOL created = CreateProcessW(nullptr, commandWide.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    if (!created) {
        CloseHandle(logHandle);
        if (log != nullptr) {
            *log = "启动 dotnet build 失败（GetLastError=" + std::to_string(GetLastError()) + "）";
        }
        return false;
    }
    const DWORD waitResult = WaitForSingleObject(process.hProcess, 120000);
    DWORD exitCode = 1;
    if (waitResult == WAIT_TIMEOUT) {
        (void)TerminateProcess(process.hProcess, 1);
    } else {
        (void)GetExitCodeProcess(process.hProcess, &exitCode);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(logHandle);
    if (log != nullptr) {
        const auto text = FileSystem::ReadText(logPath);
        *log = text.has_value() ? *text : std::string{};
    }
    return waitResult != WAIT_TIMEOUT && exitCode == 0;
}

} // namespace

void ScriptHotReload::Configure(std::string scriptsDir, std::string csprojPath,
                                std::string config, std::string builtDllPath,
                                std::string stagedDllPath) {
    m_ScriptsDir = std::move(scriptsDir);
    m_CsprojPath = std::move(csprojPath);
    m_Config = std::move(config);
    m_BuiltDllPath = std::move(builtDllPath);
    m_StagedDllPath = std::move(stagedDllPath);
    m_CurrentStagedDll = m_StagedDllPath;
    if (!m_BuildRunner) {
        m_BuildRunner = &RunDotnetBuild;
    }
    m_Configured = !m_ScriptsDir.empty() && !m_CsprojPath.empty();
    m_Dirty = false;
    m_QuietSeconds = 0.0f;
    m_PollAccumulator = 0.0f;
    m_WaitingForStop = false;
    m_Status = "空闲";
    m_Mtimes.clear();
    if (m_Configured) {
        ScanBaseline();
    }
}

void ScriptHotReload::SetBuildRunner(BuildRunner runner) {
    m_BuildRunner = std::move(runner);
}

ScriptHotReload::FileTime ScriptHotReload::ReadMtime(const std::string& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(PathFromUtf8(path), error);
    if (error) {
        return 0;
    }
    return static_cast<FileTime>(time.time_since_epoch().count());
}

void ScriptHotReload::ScanBaseline() {
    m_Mtimes.clear();
    std::error_code error;
    const auto root = PathFromUtf8(m_ScriptsDir);
    if (!std::filesystem::is_directory(root, error)) {
        return;
    }
    for (std::filesystem::recursive_directory_iterator it(
             root, std::filesystem::directory_options::skip_permission_denied, error),
         end;
         it != end; it.increment(error)) {
        if (error) {
            break;
        }
        if (!it->is_regular_file(error)) {
            continue;
        }
        const std::string path = PathToUtf8(it->path());
        const std::string lower = [&] {
            std::string text = path;
            std::transform(text.begin(), text.end(), text.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        }();
        if (lower.size() < 3 || lower.compare(lower.size() - 3, 3, ".cs") != 0) {
            continue;
        }
        if (lower.find("/obj/") != std::string::npos ||
            lower.find("/bin/") != std::string::npos) {
            continue;
        }
        m_Mtimes[path] = ReadMtime(path);
    }
}

bool ScriptHotReload::PollFiles() {
    bool changed = false;
    std::map<std::string, FileTime> current;
    std::error_code error;
    const auto root = PathFromUtf8(m_ScriptsDir);
    if (!std::filesystem::is_directory(root, error)) {
        return false;
    }
    for (std::filesystem::recursive_directory_iterator it(
             root, std::filesystem::directory_options::skip_permission_denied, error),
         end;
         it != end; it.increment(error)) {
        if (error) {
            break;
        }
        if (!it->is_regular_file(error)) {
            continue;
        }
        const std::string path = PathToUtf8(it->path());
        std::string lower = path;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.size() < 3 || lower.compare(lower.size() - 3, 3, ".cs") != 0) {
            continue;
        }
        if (lower.find("/obj/") != std::string::npos ||
            lower.find("/bin/") != std::string::npos) {
            continue;
        }
        const FileTime time = ReadMtime(path);
        current[path] = time;
        const auto found = m_Mtimes.find(path);
        if (found == m_Mtimes.end() || found->second != time) {
            changed = true;
        }
    }
    if (current.size() != m_Mtimes.size()) {
        changed = true;
    }
    if (changed) {
        m_Mtimes = std::move(current);
    }
    return changed;
}

bool ScriptHotReload::RunBuild() {
    if (!m_Configured || !m_BuildRunner) {
        return false;
    }
    ++m_BuildCount;
    m_Status = "构建中…";
    const std::string logPath = m_StagedDllPath + ".build.log";
    {
        std::error_code dirError;
        std::filesystem::create_directories(PathFromUtf8(logPath).parent_path(), dirError);
    }
    std::string buildLog;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = m_BuildRunner(m_CsprojPath, m_Config, logPath, &buildLog);
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    m_LastBuildLog = buildLog;
    if (!ok) {
        ++m_FailureCount;
        m_LastBuildSucceeded = false;
        m_LastBuildFailed = true;
        m_Status = "构建失败（保留上次成功版本）";
        GS_LOG_ERROR("脚本热重载: 构建失败 '{}'（{:.0f}ms），保留上次成功版本", m_CsprojPath, ms);
        if (!buildLog.empty()) {
            // 只输出末尾若干行，避免刷屏。
            const std::size_t limit = 1200;
            const std::string tail =
                buildLog.size() > limit ? buildLog.substr(buildLog.size() - limit) : buildLog;
            GS_LOG_ERROR("脚本构建输出:\n{}", tail);
        }
        return false;
    }
    // 复制构建产物到装载副本（每次构建独立文件名，避免旧 ALC 持有文件锁影响覆盖/装载）。
    if (!m_BuiltDllPath.empty() && !m_StagedDllPath.empty()) {
        std::string staged = m_StagedDllPath;
        const std::string suffix = "_" + std::to_string(m_BuildCount) + ".dll";
        if (staged.size() >= 4 && staged.compare(staged.size() - 4, 4, ".dll") == 0) {
            staged.resize(staged.size() - 4);
        }
        staged += suffix;
        std::error_code copyError;
        const std::filesystem::path stagedPath = PathFromUtf8(staged);
        std::filesystem::create_directories(stagedPath.parent_path(), copyError);
        std::filesystem::copy_file(PathFromUtf8(m_BuiltDllPath), stagedPath,
                                   std::filesystem::copy_options::overwrite_existing, copyError);
        if (copyError) {
            ++m_FailureCount;
            m_LastBuildSucceeded = false;
            m_LastBuildFailed = true;
            m_Status = "构建产物复制失败";
            GS_LOG_ERROR("脚本热重载: 无法复制构建产物 {} -> {}（{}）", m_BuiltDllPath, staged,
                         copyError.message());
            return false;
        }
        m_CurrentStagedDll = std::move(staged);
    }
    ++m_SuccessCount;
    m_LastBuildSucceeded = true;
    m_LastBuildFailed = false;
    m_Status = "构建成功";
    GS_LOG_INFO("脚本热重载: 构建成功 '{}'（{:.0f}ms，第 {} 次）", m_CsprojPath, ms, m_BuildCount);
    return true;
}

void ScriptHotReload::RequestApply(bool playing, Scene* scene) {
    auto& system = ScriptSystem::Instance();
    if (playing) {
        if (m_Timing == Timing::Immediate) {
            system.RequestReload(m_CurrentStagedDll);
            ++m_ReloadRequestCount;
            m_WaitingForStop = false;
            m_Status = "已请求立即热重载（安全点结算）";
            GS_LOG_INFO("脚本热重载: 已请求立即重载（播放不中断，安全点结算）");
        } else {
            m_WaitingForStop = true;
            m_Status = "等待停播后重载";
            GS_LOG_INFO("脚本热重载: 已编译，等待停止播放后重载（停播后重载模式）");
        }
        return;
    }
    system.RequestReload(m_CurrentStagedDll);
    ++m_ReloadRequestCount;
    m_WaitingForStop = false;
    m_Status = "已重载";
    if (scene != nullptr) {
        system.ApplyPendingReload(*scene);
    }
}

bool ScriptHotReload::Update(float deltaSeconds, bool playing, Scene* scene) {
    if (!m_Configured) {
        return false;
    }
    const float dt = (deltaSeconds > 0.0f && deltaSeconds < 1.0f) ? deltaSeconds : 0.0f;
    if (m_WaitingForStop && !playing) {
        m_WaitingForStop = false;
        RequestApply(false, scene);
    }
    m_PollAccumulator += dt;
    if (m_PollAccumulator >= m_PollInterval) {
        m_PollAccumulator = 0.0f;
        if (PollFiles()) {
            m_Dirty = true;
            m_QuietSeconds = 0.0f;
            m_Status = "检测到脚本改动，等待保存稳定…";
            return false; // 发现改动的这一帧不累计静默时间（debounce 从下一帧起算）
        }
    }
    if (!m_Dirty) {
        return false;
    }
    m_QuietSeconds += dt;
    if (m_QuietSeconds < m_DebounceSeconds) {
        return false;
    }
    m_Dirty = false;
    m_QuietSeconds = 0.0f;
    return BuildNow(playing, scene);
}

bool ScriptHotReload::BuildNow(bool playing, Scene* scene) {
    if (!m_Configured) {
        return false;
    }
    m_Dirty = false;
    m_QuietSeconds = 0.0f;
    if (!RunBuild()) {
        return true; // 已尝试构建（失败已记日志）
    }
    RequestApply(playing, scene);
    return true;
}

} // namespace gs::editor
