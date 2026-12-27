#include "manager/core/Launcher.h"

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <utility>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <shellapi.h>
#endif

#include "core/Log.h"
#include "manager/core/PathUtil.h"

namespace gs::manager {
namespace {

std::wstring QuoteWinArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring quoted;
    quoted.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            quoted.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
        } else {
            quoted.append(backslashes, L'\\');
            quoted.push_back(*it);
        }
    }
    quoted.push_back(L'"');
    return quoted;
}

bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) {
            return false;
        }
    }
    return true;
}

// 复制当前进程环境变量块：剔除 removeKeys 与 setVars 中将要覆盖的同名变量，再追加 setVars。
// 注意必须是"覆盖"语义——环境块里重复同名变量属于未定义行为（子进程通常取先出现的那条），
// 只追加不剔除会让 PATH 注入之类的覆盖静默失效。
std::vector<wchar_t> BuildEnvironmentBlock(const std::vector<std::wstring>& removeKeys,
                                           const std::vector<std::pair<std::wstring, std::wstring>>&
                                               setVars) {
    std::vector<std::wstring> entries;
    if (LPWCH block = GetEnvironmentStringsW()) {
        const wchar_t* cursor = block;
        while (*cursor != L'\0') {
            std::wstring entry(cursor);
            cursor += entry.size() + 1;
            const std::size_t eq = entry.find(L'=');
            if (eq == std::wstring::npos) {
                continue;
            }
            const std::wstring key = entry.substr(0, eq);
            const bool removed =
                std::any_of(removeKeys.begin(), removeKeys.end(),
                            [&](const std::wstring& k) { return EqualsIgnoreCase(key, k); }) ||
                std::any_of(setVars.begin(), setVars.end(),
                            [&](const std::pair<std::wstring, std::wstring>& kv) {
                                return EqualsIgnoreCase(key, kv.first);
                            });
            if (!removed) {
                entries.push_back(std::move(entry));
            }
        }
        FreeEnvironmentStringsW(block);
    }
    for (const auto& [key, value] : setVars) {
        entries.push_back(key + L"=" + value);
    }
    std::vector<wchar_t> out;
    for (const std::wstring& entry : entries) {
        out.insert(out.end(), entry.begin(), entry.end());
        out.push_back(L'\0');
    }
    if (out.empty()) {
        out.push_back(L'\0');
    }
    out.push_back(L'\0');
    return out;
}

// 读取当前进程的环境变量（不存在返回空串）。
std::wstring ReadCurrentEnv(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) {
        return {};
    }
    std::wstring value(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    value.resize(written < needed ? written : needed - 1);
    return value;
}

LaunchResult StartProcess(const std::string& exePath, const std::string& args,
                          const std::string& workingDir,
                          const std::vector<std::wstring>& removeEnvKeys,
                          const std::vector<std::pair<std::wstring, std::wstring>>& setEnvVars,
                          const char* label) {
    LaunchResult result;
    if (!IsRegularFile(exePath)) {
        result.message = std::string(label) + " 可执行文件不存在: " + exePath;
        return result;
    }
    const std::wstring wideExe = Utf8ToWide(exePath);
    std::wstring commandLine = QuoteWinArg(wideExe);
    if (!args.empty()) {
        commandLine += L" ";
        commandLine += Utf8ToWide(args);
    }
    std::vector<wchar_t> envBlock = BuildEnvironmentBlock(removeEnvKeys, setEnvVars);
    const std::wstring wideCwd = Utf8ToWide(workingDir);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(wideExe.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                                   CREATE_UNICODE_ENVIRONMENT, envBlock.data(),
                                   wideCwd.empty() ? nullptr : wideCwd.c_str(), &si, &pi);
    if (!ok) {
        result.message = std::string(label) + " 启动失败（错误码 " + std::to_string(GetLastError()) +
                         "）: " + exePath;
        return result;
    }
    result.ok = true;
    result.pid = static_cast<unsigned long>(pi.dwProcessId);
    result.message = std::string(label) + " 已启动（pid=" + std::to_string(result.pid) + "）: " +
                     exePath;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return result;
}

// 运行 `<exe> --version` 并捕获 stdout（诊断用，最长等待 5 秒）。
bool RunVersionQuery(const std::string& exePath, std::string& output, std::string& error) {
    output.clear();
    if (!IsRegularFile(exePath)) {
        error = "可执行文件不存在: " + exePath;
        return false;
    }
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
        error = "无法创建版本查询管道";
        return false;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = nullptr;

    std::wstring commandLine = QuoteWinArg(Utf8ToWide(exePath)) + L" --version";
    PROCESS_INFORMATION pi{};
    const BOOL created = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);
    if (!created) {
        CloseHandle(readPipe);
        error = "无法启动版本查询进程（错误码 " + std::to_string(GetLastError()) + "）";
        return false;
    }

    const ULONGLONG deadline = GetTickCount64() + 5000;
    std::string pending;
    bool exited = false;
    for (;;) {
        DWORD available = 0;
        if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
            char buffer[512];
            DWORD readBytes = 0;
            if (ReadFile(readPipe, buffer, sizeof(buffer), &readBytes, nullptr) && readBytes > 0) {
                pending.append(buffer, readBytes);
                continue;
            }
        }
        if (!exited && WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            exited = true;
            // 进程已退出：把管道里剩余字节读干净后结束。
            for (;;) {
                DWORD restAvailable = 0;
                if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &restAvailable, nullptr) ||
                    restAvailable == 0) {
                    break;
                }
                char buffer[512];
                DWORD readBytes = 0;
                if (!ReadFile(readPipe, buffer, sizeof(buffer), &readBytes, nullptr) || readBytes == 0) {
                    break;
                }
                pending.append(buffer, readBytes);
            }
            break;
        }
        if (GetTickCount64() > deadline) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            CloseHandle(readPipe);
            error = "版本查询超时（5 秒）";
            return false;
        }
        Sleep(15);
    }
    DWORD exitCode = 0;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(readPipe);
    while (!pending.empty() && (pending.back() == '\r' || pending.back() == '\n')) {
        pending.pop_back();
    }
    output = pending;
    if (exitCode != 0) {
        error = "版本查询进程退出码 " + std::to_string(exitCode);
        return false;
    }
    return true;
}

} // namespace

namespace {

std::string BuildEditorArgs(const std::string& projectDir, const std::string& startupScene,
                            const std::string& editorApi) {
    const std::string scene = startupScene.empty() ? "scenes/main.scene" : startupScene;
    const std::wstring projectArg = QuoteWinArg(Utf8ToWide("--project=" + projectDir));
    const std::wstring openArg = QuoteWinArg(Utf8ToWide("--open=" + scene));
    const std::string api = NormalizeEditorApi(editorApi);
    return WideToUtf8(projectArg + L" " + openArg) + " --api=" + api;
}

const char* SourceKey(EditorExeSource source) {
    switch (source) {
    case EditorExeSource::Snapshot:
        return "snapshot";
    case EditorExeSource::Embedded:
        return "embedded";
    case EditorExeSource::FallbackGlobal:
        return "fallback";
    }
    return "fallback";
}

} // namespace

std::string Launcher::BuildEditorCommandLine(const std::string& editorExe,
                                             const std::string& projectDir,
                                             const std::string& startupScene,
                                             const std::string& editorApi) {
    return WideToUtf8(QuoteWinArg(Utf8ToWide(editorExe))) + " " +
           BuildEditorArgs(projectDir, startupScene, editorApi);
}

EditorExeResolution Launcher::ResolveEditorExe(const ProjectInfo& project,
                                               const ManagerSettings& settings,
                                               const std::string& config) {
    EditorExeResolution result;
    result.source = EditorExeSource::FallbackGlobal;

    // 配置按 请求配置 → 另一配置 各试一次（与 LaunchGame 的 Debug↔Release 回退同口径）。
    const std::string first = config == "Release" ? "Release" : "Debug";
    const std::string second = first == "Debug" ? "Release" : "Debug";
    const std::string candidates[2] = {first, second};

    if (!project.valid) {
        result.warning = "项目无效（" + project.error + "）；无法按项目 SDK 绑定编辑器，将使用全局兜底编辑器。";
    } else if (project.sdkOk && !project.sdkPath.empty()) {
        for (const std::string& cfg : candidates) {
            const std::string exe =
                JoinPath(project.sdkPath, "bin/x64/" + cfg + "/GSEngineEditor.exe");
            if (IsRegularFile(exe)) {
                result.exePath = exe;
                result.config = cfg;
                result.sdkDir = project.sdkPath;
                result.source =
                    project.embedded ? EditorExeSource::Embedded : EditorExeSource::Snapshot;
                return result;
            }
        }
        // 快照可用但不含编辑器（历史快照 / -SkipEditor 发布）→ 回退全局兜底。
        const std::string kind = project.embedded ? "embed 快照" : "快照";
        result.warning = "该项目 SDK " + kind + "（" + project.sdkVersion +
                         "）不含编辑器（" + project.sdkPath + "/bin/x64/" + first +
                         "/GSEngineEditor.exe 不存在）；将使用全局兜底编辑器，其面板/功能可能超前于"
                         "项目 SDK，导致编辑器预览与项目编译结果不一致。";
    } else {
        // SDK 解析失败（快照被删等）：行为与现状一致（仍可用全局编辑器打开），但绝不静默。
        result.warning = "项目 SDK 解析失败（" + project.sdkError +
                         "）；无法使用与 SDK 绑定的编辑器，将回退到全局兜底编辑器（面板/功能可能"
                         "与项目 SDK 不一致）。";
    }

    result.exePath = settings.editorExe;
    result.config.clear();
    result.sdkDir.clear();
    return result;
}

std::string Launcher::DescribeEditorSource(const ProjectInfo& project,
                                           const EditorExeResolution& resolved) {
    switch (resolved.source) {
    case EditorExeSource::Snapshot:
        return resolved.config == "Debug" ? "[快照 " + project.sdkVersion + "]"
                                          : "[快照 " + project.sdkVersion + "/" + resolved.config + "]";
    case EditorExeSource::Embedded:
        return resolved.config == "Debug" ? "[embed " + project.sdkVersion + "]"
                                          : "[embed " + project.sdkVersion + "/" + resolved.config + "]";
    case EditorExeSource::FallbackGlobal:
        return "[全局兜底]";
    }
    return "[全局兜底]";
}

LaunchResult Launcher::LaunchGame(const ProjectInfo& project, const std::string& config) {
    LaunchResult result;
    if (!project.valid) {
        result.message = "无法启动游戏：" + project.error;
        return result;
    }
    const std::string configs[2] = {config, config == "Debug" ? "Release" : "Debug"};
    std::string exePath;
    for (const std::string& cfg : configs) {
        const std::string candidate =
            JoinPath(project.dir, "build/" + cfg + "/" + project.name + ".exe");
        if (IsRegularFile(candidate)) {
            exePath = candidate;
            break;
        }
    }
    if (exePath.empty()) {
        result.message = "未找到游戏可执行文件: " +
                         JoinPath(project.dir, "build/" + config + "/" + project.name +
                                                  ".exe") +
                         "（请先用 VS 或构建脚本编译项目）";
        return result;
    }
    result = StartProcess(exePath, {}, project.dir, {L"GS_ASSETS"}, {}, "游戏");
    if (result.ok) {
        GS_LOG_INFO("启动器: {} cwd={}", result.message, project.dir);
    } else {
        GS_LOG_WARN("启动器: {}", result.message);
    }
    return result;
}

LaunchResult Launcher::LaunchEditor(const ProjectInfo& project, const ManagerSettings& settings) {
    const EditorExeResolution resolved = ResolveEditorExe(project, settings);
    return LaunchEditorResolved(project, settings, resolved);
}

LaunchResult Launcher::LaunchEditorResolved(const ProjectInfo& project,
                                            const ManagerSettings& settings,
                                            const EditorExeResolution& resolved) {
    LaunchResult result;
    if (!project.valid) {
        result.message = "无法启动编辑器：" + project.error;
        return result;
    }
    if (!IsDirectory(JoinPath(project.dir, "assets"))) {
        result.message = "项目缺少 assets 目录: " + JoinPath(project.dir, "assets");
        return result;
    }
    if (!resolved.warning.empty()) {
        GS_LOG_WARN("启动器: 编辑器回退全局兜底（{}）: {}", SourceKey(resolved.source),
                    resolved.warning);
    }
    if (resolved.source == EditorExeSource::FallbackGlobal) {
        if (resolved.exePath.empty()) {
            result.message =
                "无法启动编辑器：未配置全局兜底编辑器（设置页 editorExe），且项目 SDK 快照不含编辑器";
            GS_LOG_WARN("启动器: {}", result.message);
            return result;
        }
        if (!IsRegularFile(resolved.exePath)) {
            result.message = "无法启动编辑器：全局兜底编辑器不存在: " + resolved.exePath;
            GS_LOG_WARN("启动器: {}（{}）", result.message,
                        resolved.warning.empty() ? "项目 SDK 快照不含编辑器" : resolved.warning);
            return result;
        }
    }

    // M4：--project 让编辑器自行把资源根切到 <项目>/assets、状态写 <项目>/.editor；
    // 这里仍剔除父进程遗留的 GS_ASSETS，避免环境变量越权覆盖。
    // 快照来源时把 <快照>/bin/x64 覆盖进子进程 PATH，作为 SDL3.dll 之外将来新增第三方 DLL 的
    // 兜底加载路径（exe 同目录已自带 SDL3.dll 影子副本）。
    const std::string api = NormalizeEditorApi(settings.editorApi);
    std::vector<std::pair<std::wstring, std::wstring>> env;
    if (resolved.source != EditorExeSource::FallbackGlobal && !resolved.sdkDir.empty()) {
        const std::wstring binDir = Utf8ToWide(JoinPath(resolved.sdkDir, "bin/x64"));
        const std::wstring currentPath = ReadCurrentEnv(L"PATH");
        const std::wstring newPath =
            currentPath.empty() ? binDir : (binDir + L";" + currentPath);
        env.emplace_back(L"PATH", newPath);
    }

    result = StartProcess(resolved.exePath, BuildEditorArgs(project.dir, project.startupScene, api),
                          project.dir, {L"GS_ASSETS"}, env, "编辑器");
    const std::string tag = DescribeEditorSource(project, resolved);
    if (result.ok) {
        result.message += " " + tag;
        GS_LOG_INFO("启动器: {} --project={} --api={} source={} exe={}", result.message, project.dir,
                    api, SourceKey(resolved.source), resolved.exePath);
    } else {
        GS_LOG_WARN("启动器: {} {}", result.message, tag);
    }
    return result;
}

bool Launcher::QueryEditorVersion(const std::string& exePath, std::string& version,
                                  std::string& error) {
    version.clear();
    error.clear();
    std::string output;
    if (!RunVersionQuery(exePath, output, error)) {
        return false;
    }
    const std::string prefix = "GSEngineEditor ";
    const std::size_t pos = output.find(prefix);
    if (pos == std::string::npos) {
        error = "输出中没有版本行: " + output;
        return false;
    }
    std::size_t start = pos + prefix.size();
    std::size_t end = start;
    while (end < output.size() && output[end] != '\r' && output[end] != '\n' &&
           output[end] != ' ') {
        ++end;
    }
    version = output.substr(start, end - start);
    if (version.empty()) {
        error = "版本行为空: " + output;
        return false;
    }
    return true;
}

EditorVersionCheck Launcher::EvaluateEditorVersion(const std::string& version,
                                                   const std::string& errorReason,
                                                   const std::string& exePath,
                                                   const std::string& editorLabel,
                                                   const std::string& expectedVersion,
                                                   const std::string& expectedLabel,
                                                   bool isFallback) {
    EditorVersionCheck check;
    if (version.empty()) {
        check.mismatch = true;
        check.message = "无法检测" + editorLabel + "版本: " + errorReason +
                        (exePath.empty() ? std::string() : "（" + exePath + "）");
        return check;
    }
    check.message = editorLabel + "版本: " + version + "（" + exePath + "）";
    if (expectedVersion.empty()) {
        check.message += "；无预期 SDK 版本可比较";
        return check;
    }
    const std::string expectedPart = expectedLabel + "（" + expectedVersion + "）";
    if (version == expectedVersion) {
        check.message += "；与" + expectedPart + "一致";
        return check;
    }
    // dev = 未注入 GS_ENGINE_COMMIT 的本地手工构建（走 export_sdk.ps1 发布的 exe 才带版本号）。
    if (version == "dev") {
        check.mismatch = true;
        check.message += "；与" + expectedPart +
                         "无法确认：dev 为未注入版本号的本地构建，无法判定它是否对应该项目 SDK";
        return check;
    }
    check.mismatch = true;
    check.message += "；与" + expectedPart + "不一致：";
    check.message += isFallback ? "全局兜底时编辑器功能可能超前于项目 SDK"
                                : "快照内编辑器与项目声明的 SDK 版本不符（快照可能被替换）";
    return check;
}

bool Launcher::OpenFolder(const std::string& dir, std::string& error) {
    if (!IsDirectory(dir)) {
        error = "目录不存在: " + dir;
        return false;
    }
    const HINSTANCE hinst = ShellExecuteW(nullptr, L"open", Utf8ToWide(dir).c_str(), nullptr,
                                          nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<std::intptr_t>(hinst) <= 32) {
        error = "无法打开资源管理器: " + dir;
        return false;
    }
    return true;
}

} // namespace gs::manager
