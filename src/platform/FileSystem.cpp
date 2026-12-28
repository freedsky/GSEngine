#include "platform/FileSystem.h"

#include "core/Log.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace gs {
namespace {

namespace fs = std::filesystem;

// 把 UTF-8 路径转成宽字符路径。
// 为什么不能直接 fs::path(std::string)：MSVC 把窄字符按系统代码页（中文 Windows 是 GBK）解释，
// 工程内路径一律 UTF-8 —— 含中文的路径会解码失败并抛 std::system_error（工程禁用异常 → abort）。
// 这里显式按 UTF-8 解码；万一调用方给的本来就不是合法 UTF-8，退回系统代码页解释。
fs::path ToPath(std::string_view path) {
    if (path.empty()) {
        return {};
    }
#if defined(_WIN32)
    const int srcLength = static_cast<int>(path.size());
    int wideLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), srcLength,
                                         nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (wideLength <= 0) {
        codePage = CP_ACP;
        flags = 0;
        wideLength = MultiByteToWideChar(codePage, flags, path.data(), srcLength, nullptr, 0);
        if (wideLength <= 0) {
            return {};
        }
    }
    std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
    MultiByteToWideChar(codePage, flags, path.data(), srcLength, wide.data(), wideLength);
    return fs::path(wide);
#else
    return fs::path(std::string(path));
#endif
}

} // namespace

bool FileSystem::WriteText(std::string_view path, std::string_view text) {
    std::ofstream file(ToPath(path), std::ios::binary | std::ios::trunc);
    if (!file) {
        GS_LOG_ERROR("写入文件失败: 无法创建 {}", path);
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) {
        GS_LOG_ERROR("写入文件失败: 写入中断 {}", path);
        return false;
    }
    return true;
}

std::optional<std::string> FileSystem::ReadText(std::string_view path) {
    std::ifstream file(ToPath(path), std::ios::binary);
    if (!file) {
        GS_LOG_ERROR("打开文件失败: {}", path);
        return std::nullopt;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0) {
        GS_LOG_ERROR("读取文件大小失败: {}", path);
        return std::nullopt;
    }
    file.seekg(0, std::ios::beg);

    std::string data;
    data.resize(static_cast<std::size_t>(size));

    if (size > 0) {
        file.read(data.data(), static_cast<std::streamsize>(size));
        if (!file) {
            GS_LOG_ERROR("读取文件失败: {}", path);
            return std::nullopt;
        }
    }

    return data;
}

std::optional<std::vector<u8>> FileSystem::ReadBinary(std::string_view path) {
    std::ifstream file(ToPath(path), std::ios::binary);
    if (!file) {
        GS_LOG_ERROR("打开文件失败: {}", path);
        return std::nullopt;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0) {
        GS_LOG_ERROR("读取文件大小失败: {}", path);
        return std::nullopt;
    }
    file.seekg(0, std::ios::beg);

    std::vector<u8> data(static_cast<std::size_t>(size));

    if (size > 0) {
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
        if (!file) {
            GS_LOG_ERROR("读取文件失败: {}", path);
            return std::nullopt;
        }
    }

    return data;
}

bool FileSystem::Exists(std::string_view path) {
    std::error_code error;
    const bool exists = fs::exists(ToPath(path), error);
    // 查询本身失败（权限、路径非法）也当作不存在，避免把错误码漏给上层。
    return !error && exists;
}

bool FileSystem::RemoveFile(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::error_code error;
    // 不存在时 fs::remove 返回 false 且 error 为空：统一按"没有删到文件"处理。
    const bool removed = fs::remove(ToPath(path), error);
    return removed && !error;
}

bool FileSystem::CreateDirectories(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::error_code error;
    const bool created = fs::create_directories(ToPath(path), error);
    if (error) {
        GS_LOG_ERROR("创建目录失败: {} ({})", path, error.message());
        return false;
    }
    return created || fs::is_directory(ToPath(path));
}

bool FileSystem::RemoveEmptyDirectory(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::error_code error;
    const bool removed = fs::remove(ToPath(path), error);
    return removed && !error;
}

std::optional<i64> FileSystem::LastWriteTime(std::string_view path) {
    std::error_code error;
    const fs::file_time_type fileTime = fs::last_write_time(ToPath(path), error);
    if (error) {
        GS_LOG_WARN("查询修改时间失败: {} ({})", path, error.message());
        return std::nullopt;
    }

    // file_clock 的纪元与 system_clock 不同，必须显式转换。
    const auto systemTime = std::chrono::clock_cast<std::chrono::system_clock>(fileTime);
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(systemTime.time_since_epoch());
    return static_cast<i64>(seconds.count());
}

std::optional<std::vector<FileSystem::DirEntry>> FileSystem::ListDirectory(
    std::string_view path) {
    std::error_code error;
    fs::directory_iterator it(ToPath(path), fs::directory_options::skip_permission_denied,
                             error);
    if (error) {
        // 不是目录 / 不存在 / 无权限：统一空值，由调用方决定是否告警（比如面板只提示一次）。
        return std::nullopt;
    }

    std::vector<DirEntry> entries;
    const fs::directory_iterator end;
    for (; it != end; it.increment(error)) {
        if (error) {
            break; // 迭代中途出错：保留已经读到的部分，不让整个目录不可用
        }

        DirEntry entry;
        // 文件名转 UTF-8：MSVC 上 path::string() 返回系统代码页（中文 Windows 是 GBK），
        // 而工程内字符串一律 UTF-8（日志 / JSON / ImGui 都是），必须显式走 u8string。
        const std::u8string u8Name = it->path().filename().u8string();
        entry.name.assign(reinterpret_cast<const char*>(u8Name.data()), u8Name.size());

        // 单项类型查询失败时按"文件"处理：宁可点不开，也不要误当目录递归。
        std::error_code typeError;
        entry.isDirectory = it->is_directory(typeError) && !typeError;
        entries.push_back(std::move(entry));
    }

    std::sort(entries.begin(), entries.end(), [](const DirEntry& a, const DirEntry& b) {
        return a.name < b.name;
    });
    return entries;
}

} // namespace gs
