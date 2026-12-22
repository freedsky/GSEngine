#include "editor/core/ProjectMode.h"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include "core/Log.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

namespace fs = std::filesystem;

#if defined(_WIN32)
std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int length =
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        length);
    return wide;
}
#endif

fs::path FsPathFromUtf8(const std::string& text) {
#if defined(_WIN32)
    return fs::path(Utf8ToWide(text));
#else
    return fs::path(text);
#endif
}

std::string PathToUtf8(const fs::path& path) {
#if defined(_WIN32)
    const std::wstring wide = path.generic_wstring();
    if (wide.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), length,
                        nullptr, nullptr);
    return out;
#else
    return path.generic_string();
#endif
}

std::string TrimSpaces(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return text.substr(begin, end - begin);
}

void StripTrailingSlash(std::string& path) {
    // 保留盘符根（"D:/"）与 POSIX 根（"/"）。
    while (path.size() > 1 && path.back() == '/') {
        if (path.size() == 3 && path[1] == ':') {
            break;
        }
        path.pop_back();
    }
}

std::string DirectoryName(const std::string& normalizedDir) {
    const std::size_t slash = normalizedDir.find_last_of('/');
    if (slash == std::string::npos) {
        return normalizedDir;
    }
    return slash + 1 < normalizedDir.size() ? normalizedDir.substr(slash + 1) : normalizedDir;
}

std::string ReadProjectName(const std::string& projectDir) {
    const auto text = gs::FileSystem::ReadText(projectDir + "/project.json");
    if (!text) {
        return {};
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return {};
    }
    const auto it = root.find("name");
    if (it == root.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

} // namespace

EditorProjectMode ResolveProjectMode(const std::string& rawProjectPath) {
    EditorProjectMode mode;
    std::string raw = TrimSpaces(rawProjectPath);
    if (raw.empty()) {
        mode.error = "项目路径为空";
        return mode;
    }
    for (char& ch : raw) {
        if (ch == '\\') {
            ch = '/';
        }
    }

    std::error_code ec;
    fs::path path = FsPathFromUtf8(raw);
    if (path.is_relative()) {
        path = fs::absolute(path, ec);
        if (ec) {
            mode.error = "无法解析项目路径（" + ec.message() + "）: " + raw;
            return mode;
        }
    }
    path = path.lexically_normal();
    std::string projectDir = PathToUtf8(path);
    StripTrailingSlash(projectDir);
    if (projectDir.empty() || !fs::is_directory(FsPathFromUtf8(projectDir), ec) || ec) {
        mode.error = "项目目录不存在: " + raw;
        return mode;
    }

    const std::string assetsDir = projectDir + "/assets";
    if (!fs::is_directory(FsPathFromUtf8(assetsDir), ec) || ec) {
        mode.error = "项目缺少 assets 目录: " + assetsDir;
        return mode;
    }

    mode.active = true;
    mode.projectDir = projectDir;
    std::string name = ReadProjectName(projectDir);
    if (name.empty()) {
        name = DirectoryName(projectDir);
    }
    mode.projectName = std::move(name);
    mode.assetsDir = assetsDir;
    mode.stateDir = projectDir + "/.editor";
    mode.settingsPath = mode.stateDir + "/editor.settings.json";
    mode.iniPath = mode.stateDir + "/imgui.ini";
    return mode;
}

bool EnsureProjectStateDir(EditorProjectMode& mode) {
    if (!mode.active || mode.stateDir.empty()) {
        return false;
    }
    std::error_code ec;
    fs::create_directories(FsPathFromUtf8(mode.stateDir), ec);
    if (ec || !fs::is_directory(FsPathFromUtf8(mode.stateDir), ec)) {
        GS_LOG_WARN("编辑器: 创建项目状态目录失败: {}（{}）；editor.settings.json/imgui.ini 回退 exe 同目录",
                    mode.stateDir, ec ? ec.message() : std::string{"目录不可用"});
        mode.stateDir.clear();
        mode.settingsPath.clear();
        mode.iniPath.clear();
        return false;
    }
    return true;
}

bool ApplyProjectModeEnvironment(const EditorProjectMode& mode) {
    if (!mode.active) {
        return false;
    }
#if defined(_WIN32)
    const std::wstring wide = Utf8ToWide(mode.assetsDir);
    if (wide.empty()) {
        return false;
    }
    return SetEnvironmentVariableW(L"GS_ASSETS", wide.c_str()) != 0;
#else
    return setenv("GS_ASSETS", mode.assetsDir.c_str(), 1) == 0;
#endif
}

} // namespace gs::editor
