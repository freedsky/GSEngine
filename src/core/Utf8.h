#pragma once

#include <string>
#include <string_view>

#include "core/Types.h"

namespace eva {

// UTF-8 编解码。
//
// 为什么要单独一层：`.fnt` 里的 `char id` 是 **Unicode 码位**，而中文字一个字
// 在 UTF-8 里占 3 个字节。任何"按字节切分"的文本处理都会把字切碎，
// 结果就是一排方块或乱码。所以文本进入排版前必须先进这里解码。
//
// 只做最小集合：解码一个、追加一个、数个数。不做规范化、不做大小写、
// 不处理组合字符（游戏文本不需要）。
namespace utf8 {

// 解码 s 开头的一个码位，返回消耗的字节数；*codepoint 写入解码结果。
//
// 遇到非法序列返回 0，且不修改 *codepoint。非法包括：
//   - 孤立的续字节（0x80..0xBF 开头）
//   - 截断的多字节序列
//   - 超长编码（例如用 2 字节表示 U+0041）
//   - 代理对 U+D800..U+DFFF（UTF-8 不允许出现）
//   - 超出 U+10FFFF
//
// 返回 0 时调用方应该跳过 1 字节继续，否则会死循环。
[[nodiscard]] usize Decode(std::string_view s, u32* codepoint) noexcept;

// 把码位写成 UTF-8 追加到 out。非法码位写入 U+FFFD（替换字符）。
void Append(std::string& out, u32 codepoint);

// 码位个数。注意这不等同于"肉眼看到的字符数"（emoji 组合会被算成多个）。
[[nodiscard]] usize Length(std::string_view s) noexcept;

// 是否为合法的 UTF-8（用于校验外部输入的 .fnt / 文本文件）。
[[nodiscard]] bool IsValid(std::string_view s) noexcept;

} // namespace utf8

} // namespace eva
