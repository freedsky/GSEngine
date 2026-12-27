#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace gs::manager {

// 管理器 core 层的路径工具：全部以 UTF-8（'/' 分隔）对外，内部转 std::filesystem::path
// 宽字符路径，保证中文/空格路径可用（与引擎 gs::FileSystem 口径一致）。
// 所有函数不抛异常：失败返回空值 / false / 0。

[[nodiscard]] std::wstring Utf8ToWide(std::string_view utf8);
[[nodiscard]] std::string WideToUtf8(std::wstring_view wide);

[[nodiscard]] std::filesystem::path ToFsPath(std::string_view utf8);
[[nodiscard]] std::string FromFsPath(const std::filesystem::path& path);

// '\' → '/'，去尾部 '/'（根路径 "D:/" 保留末尾 '/'），折叠重复分隔符。
[[nodiscard]] std::string NormalizePath(std::string_view path);
// 相对路径转绝对路径（基于当前工作目录）；失败返回规范化后的原值。
[[nodiscard]] std::string AbsolutePath(std::string_view path);
[[nodiscard]] std::string JoinPath(std::string_view a, std::string_view b);

[[nodiscard]] bool PathExists(std::string_view path);
[[nodiscard]] bool IsDirectory(std::string_view path);
[[nodiscard]] bool IsRegularFile(std::string_view path);
[[nodiscard]] bool CreateDirectories(std::string_view path);
[[nodiscard]] bool CopyTree(std::string_view src, std::string_view dst);
[[nodiscard]] bool RemoveFile(std::string_view path);
// 递归清除只读属性（Windows；其它平台无操作）。删含只读文件的目录（如 embed 的 engine-sdk 快照）
// 前先调用，否则 remove_all 会因权限失败。
void ClearReadOnlyRecursive(std::string_view path);
// 递归设置文件只读属性（Windows；其它平台无操作）。返回是否全部成功（目录不存在返回 false）。
[[nodiscard]] bool MarkTreeReadOnly(std::string_view path);
// 递归删除目录/文件；不存在视为成功。只接受非空且非根路径（防误删）。
[[nodiscard]] bool RemoveAll(std::string_view path);
[[nodiscard]] std::uintmax_t FileSize(std::string_view path);
[[nodiscard]] std::uintmax_t DirectorySize(std::string_view path);
[[nodiscard]] std::vector<std::string> ListSubdirectories(std::string_view path);

// 当前 exe 所在目录（UTF-8，'/' 分隔，不带末尾 '/'）；失败返回 "."。
[[nodiscard]] std::string ExecutableDirectory();

} // namespace gs::manager
