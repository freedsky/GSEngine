#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Types.h"

namespace eva {

// 文件读取接口。只读，不做缓存、不管资源根目录（那是 AssetPaths 的事）。
//
// 约定：
//   - 路径统一写 '/'，内部用 std::filesystem 处理平台差异；
//   - 失败一律返回 std::optional 的空值，不抛异常（工程约定）；
//   - 全部是静态函数、无状态，可以从任意线程并发调用。
//
// 为什么放在 platform 而不是 assets：
//   打开文件是操作系统能力；assets 只负责"读什么、怎么解释"。
class FileSystem {
public:
    // 读取整个文本文件。返回原始字节，不做换行转换。
    [[nodiscard]] static std::optional<std::string> ReadText(std::string_view path);

    // 读取整个二进制文件。
    // 用 vector<u8> 而不是 string：二进制可能包含 0x00，
    // 且 u8 明确表示"这是字节，不是字符"。
    [[nodiscard]] static std::optional<std::vector<u8>> ReadBinary(std::string_view path);

    [[nodiscard]] static bool Exists(std::string_view path);

    // 最后修改时间（Unix 时间戳，秒）。M2 的热重载靠它判断文件是否变了。
    [[nodiscard]] static std::optional<i64> LastWriteTime(std::string_view path);
};

} // namespace eva
