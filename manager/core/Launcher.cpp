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

// 复制当前进程环境变量块，剔除 removeKeys 并写入 setVars（key→value）。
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
            const bool removed = std::any_of(removeKeys.begin(), removeKeys.end(),
                                             [&](const std::wstring& k) {
                                                 return EqualsIgnoreCase(key, k);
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

} // namespace

std::string Launcher::BuildEditorCommandLine(const std::string& editorExe,
                                             const std::string& projectDir,
                                             const std::string& startupScene,
                                             const std::string& editorApi) {
    return WideToUtf8(QuoteWinArg(Utf8ToWide(editorExe))) + " " +
           BuildEditorArgs(projectDir, startupScene, editorApi);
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
    LaunchResult result;
    if (!project.valid) {
        result.message = "无法启动编辑器：" + project.error;
        return result;
    }
    if (!IsDirectory(JoinPath(project.dir, "assets"))) {
        result.message = "项目缺少 assets 目录: " + JoinPath(project.dir, "assets");
        return result;
    }
    // M4：--project 让编辑器自行把资源根切到 <项目>/assets、状态写 <项目>/.editor；
    // 这里仍剔除父进程遗留的 GS_ASSETS，避免环境变量越权覆盖。
    const std::string api = NormalizeEditorApi(settings.editorApi);
    result = StartProcess(settings.editorExe,
                          BuildEditorArgs(project.dir, project.startupScene, api), project.dir,
                          {L"GS_ASSETS"}, {}, "编辑器");
    if (result.ok) {
        GS_LOG_INFO("启动器: {} --project={} --api={}", result.message, project.dir, api);
    } else {
        GS_LOG_WARN("启动器: {}", result.message);
    }
    return result;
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
