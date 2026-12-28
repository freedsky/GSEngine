#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Types.h"

namespace gs {

// 文件读写接口。不做缓存、不管资源根目录（那是 AssetPaths 的事）。
//
// 约定：
//   - 路径一律 UTF-8（Windows 下内部按 UTF-8→宽字符转换，中文路径可用）；
//   - 路径统一写 '/'，内部用 std::filesystem 处理平台差异；
//   - 失败一律返回 std::optional 的空值，不抛异常（工程约定）；
//   - 全部是静态函数、无状态，可以从任意线程并发调用。
//
// 为什么放在 platform 而不是 assets：
//   打开文件是操作系统能力；assets 只负责"读什么、怎么解释"。
class FileSystem {
public:
    // 目录项：只有文件名（不含目录，名字为 UTF-8）与"是不是目录"。
    struct DirEntry {
        std::string name;
        bool isDirectory = false;
    };

    // 读取整个文本文件。返回原始字节，不做换行转换。
    [[nodiscard]] static std::optional<std::string> ReadText(std::string_view path);

    // 写入整个文本文件（覆盖写）。失败返回 false 并记录日志，不抛异常。
    [[nodiscard]] static bool WriteText(std::string_view path, std::string_view text);

    // 读取整个二进制文件。
    // 用 vector<u8> 而不是 string：二进制可能包含 0x00，
    // 且 u8 明确表示"这是字节，不是字符"。
    [[nodiscard]] static std::optional<std::vector<u8>> ReadBinary(std::string_view path);

    [[nodiscard]] static bool Exists(std::string_view path);

    // 删除单个文件（UTF-8 路径，Windows 下经 ToPath 转宽字符）。
    // 确实删掉了文件返回 true；文件不存在或删除失败返回 false，不抛异常。
    [[nodiscard]] static bool RemoveFile(std::string_view path);

    // 递归创建目录（已存在视为成功）。M16.3 世界生成工具写 cells/ 用。
    [[nodiscard]] static bool CreateDirectories(std::string_view path);

    // 删除空目录（非递归；目录非空/不存在/失败返回 false）。测试临时目录清理用。
    [[nodiscard]] static bool RemoveEmptyDirectory(std::string_view path);

    // 最后修改时间（Unix 时间戳，秒）。M2 的热重载靠它判断文件是否变了。
    [[nodiscard]] static std::optional<i64> LastWriteTime(std::string_view path);

    // 列出目录的直接子项（不递归），按名称排序，隐藏项包含在内。
    // 路径是文件/不存在/不可读 → nullopt（不抛异常，与其它函数一致）。
    [[nodiscard]] static std::optional<std::vector<DirEntry>> ListDirectory(
        std::string_view path);
};

} // namespace gs
