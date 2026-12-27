#include "manager/core/PathUtil.h"

#include <algorithm>
#include <cwctype>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace gs::manager {
namespace {

namespace fs = std::filesystem;

bool IsRootPath(const std::string& normalized) {
    if (normalized.empty()) {
        return true;
    }
    if (normalized == "/") {
        return true;
    }
    if (normalized.size() == 3 && normalized[1] == ':' && normalized[2] == '/') {
        return true;
    }
    return false;
}

} // namespace

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
#if defined(_WIN32)
    const int srcLength = static_cast<int>(utf8.size());
    int wideLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), srcLength,
                                         nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (wideLength <= 0) {
        // 非合法 UTF-8 时退回系统代码页，避免路径直接变成空串。
        codePage = CP_ACP;
        flags = 0;
        wideLength = MultiByteToWideChar(codePage, flags, utf8.data(), srcLength, nullptr, 0);
        if (wideLength <= 0) {
            return {};
        }
    }
    std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
    MultiByteToWideChar(codePage, flags, utf8.data(), srcLength, wide.data(), wideLength);
    return wide;
#else
    return std::wstring(utf8.begin(), utf8.end());
#endif
}

std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
#if defined(_WIN32)
    const int srcLength = static_cast<int>(wide.size());
    const int utf8Length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), srcLength, nullptr, 0,
                                               nullptr, nullptr);
    if (utf8Length <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(utf8Length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), srcLength, utf8.data(), utf8Length, nullptr,
                        nullptr);
    return utf8;
#else
    return std::string(wide.begin(), wide.end());
#endif
}

fs::path ToFsPath(std::string_view utf8) {
    return fs::path(Utf8ToWide(utf8));
}

std::string FromFsPath(const fs::path& path) {
    return NormalizePath(WideToUtf8(path.wstring()));
}

std::string NormalizePath(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    for (const char c : path) {
        out.push_back(c == '\\' ? '/' : c);
    }
    // 折叠重复 '/'（保留开头 "//" 或盘符后单斜杠语义：Windows 下 "//server" 少见，这里直接折叠）
    std::string collapsed;
    collapsed.reserve(out.size());
    for (const char c : out) {
        if (c == '/' && !collapsed.empty() && collapsed.back() == '/') {
            continue;
        }
        collapsed.push_back(c);
    }
    while (collapsed.size() > 1 && collapsed.back() == '/' && !IsRootPath(collapsed)) {
        if (collapsed.size() == 3 && collapsed[1] == ':') {
            break;
        }
        collapsed.pop_back();
    }
    // "D:" → "D:/"
    if (collapsed.size() == 2 && collapsed[1] == ':') {
        collapsed.push_back('/');
    }
    return collapsed;
}

std::string AbsolutePath(std::string_view path) {
    const std::string normalized = NormalizePath(path);
    if (normalized.empty()) {
        return {};
    }
    std::error_code ec;
    const fs::path absolute = fs::absolute(ToFsPath(normalized), ec);
    if (ec) {
        return normalized;
    }
    return FromFsPath(absolute.lexically_normal());
}

std::string JoinPath(std::string_view a, std::string_view b) {
    const std::string na = NormalizePath(a);
    const std::string nb = NormalizePath(b);
    if (na.empty()) {
        return nb;
    }
    if (nb.empty()) {
        return na;
    }
    if (nb.size() >= 2 && nb[1] == ':') {
        return nb; // b 已是绝对路径
    }
    if (na.back() == '/') {
        return na + nb;
    }
    return na + "/" + nb;
}

bool PathExists(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    return fs::exists(ToFsPath(path), ec) && !ec;
}

bool IsDirectory(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    return fs::is_directory(ToFsPath(path), ec) && !ec;
}

bool IsRegularFile(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    return fs::is_regular_file(ToFsPath(path), ec) && !ec;
}

bool CreateDirectories(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    fs::create_directories(ToFsPath(path), ec);
    // 已存在目录时 create_directories 返回 false 且 ec 为空：视为成功。
    return !ec && IsDirectory(path);
}

bool CopyTree(std::string_view src, std::string_view dst) {
    if (!IsDirectory(src) || PathExists(dst)) {
        return false;
    }
    std::error_code ec;
    fs::copy(ToFsPath(src), ToFsPath(dst),
             fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    if (ec) {
        return false;
    }
    return true;
}

bool RemoveFile(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    return fs::remove(ToFsPath(path), ec) && !ec;
}

void ClearReadOnlyRecursive(std::string_view path) {
#if defined(_WIN32)
    if (path.empty() || !IsDirectory(path)) {
        return;
    }
    std::error_code ec;
    fs::recursive_directory_iterator it(ToFsPath(path),
                                        fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    while (!ec && it != end) {
        std::error_code entryEc;
        if (it->is_regular_file(entryEc) && !entryEc) {
            const std::wstring wide = it->path().wstring();
            const DWORD attrs = GetFileAttributesW(wide.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
                SetFileAttributesW(wide.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
            }
        }
        it.increment(ec);
    }
#else
    (void)path;
#endif
}

bool MarkTreeReadOnly(std::string_view path) {
#if defined(_WIN32)
    if (path.empty() || !IsDirectory(path)) {
        return false;
    }
    std::error_code ec;
    fs::recursive_directory_iterator it(ToFsPath(path),
                                        fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    bool allOk = true;
    while (!ec && it != end) {
        std::error_code entryEc;
        if (it->is_regular_file(entryEc) && !entryEc) {
            const std::wstring wide = it->path().wstring();
            const DWORD attrs = GetFileAttributesW(wide.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES &&
                !SetFileAttributesW(wide.c_str(), attrs | FILE_ATTRIBUTE_READONLY)) {
                allOk = false;
            }
        }
        it.increment(ec);
    }
    return allOk && !ec;
#else
    (void)path;
    return true;
#endif
}

bool RemoveAll(std::string_view path) {
    const std::string normalized = NormalizePath(path);
    if (IsRootPath(normalized)) {
        return false;
    }
    std::error_code ec;
    fs::remove_all(ToFsPath(normalized), ec);
    return !ec;
}

std::uintmax_t FileSize(std::string_view path) {
    std::error_code ec;
    const auto size = fs::file_size(ToFsPath(path), ec);
    return ec ? 0 : static_cast<std::uintmax_t>(size);
}

std::uintmax_t DirectorySize(std::string_view path) {
    if (!IsDirectory(path)) {
        return 0;
    }
    std::uintmax_t total = 0;
    std::error_code ec;
    fs::recursive_directory_iterator it(ToFsPath(path),
                                        fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    while (!ec && it != end) {
        std::error_code entryEc;
        if (it->is_regular_file(entryEc) && !entryEc) {
            const auto size = it->file_size(entryEc);
            if (!entryEc) {
                total += static_cast<std::uintmax_t>(size);
            }
        }
        it.increment(ec);
    }
    return total;
}

std::vector<std::string> ListSubdirectories(std::string_view path) {
    std::vector<std::string> result;
    if (!IsDirectory(path)) {
        return result;
    }
    std::error_code ec;
    fs::directory_iterator it(ToFsPath(path), fs::directory_options::skip_permission_denied, ec);
    const fs::directory_iterator end;
    while (!ec && it != end) {
        std::error_code entryEc;
        if (it->is_directory(entryEc) && !entryEc) {
            result.push_back(FromFsPath(it->path().filename()));
        }
        it.increment(ec);
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::string ExecutableDirectory() {
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD capacity = static_cast<DWORD>(MAX_PATH * 4);
    const DWORD length = GetModuleFileNameW(nullptr, buffer, capacity);
    if (length > 0 && length < capacity) {
        const fs::path exePath{buffer};
        return NormalizePath(WideToUtf8(exePath.parent_path().wstring()));
    }
#endif
    return ".";
}

} // namespace gs::manager
