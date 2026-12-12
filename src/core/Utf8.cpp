#include "core/Utf8.h"

namespace eva {
namespace utf8 {

usize Decode(std::string_view s, u32* codepoint) noexcept {
    if (s.empty() || codepoint == nullptr) return 0;

    const auto b0 = static_cast<u8>(s[0]);
    if (b0 < 0x80) {
        *codepoint = b0;
        return 1;
    }

    usize length = 0;
    u32 value = 0;
    if ((b0 & 0xE0) == 0xC0) {
        length = 2;
        value = b0 & 0x1Fu;
    } else if ((b0 & 0xF0) == 0xE0) {
        length = 3;
        value = b0 & 0x0Fu;
    } else if ((b0 & 0xF8) == 0xF0) {
        length = 4;
        value = b0 & 0x07u;
    } else {
        return 0; // 续字节或 0xF8..0xFF
    }

    if (s.size() < length) return 0;

    for (usize i = 1; i < length; ++i) {
        const auto b = static_cast<u8>(s[i]);
        if ((b & 0xC0) != 0x80) return 0;
        value = (value << 6) | (b & 0x3Fu);
    }

    // 超长编码：同一个码位有唯一的最短表示，出现了就说明数据有问题。
    if (length == 2 && value < 0x80) return 0;
    if (length == 3 && value < 0x800) return 0;
    if (length == 4 && value < 0x10000) return 0;

    if (value > 0x10FFFF) return 0;
    if (value >= 0xD800 && value <= 0xDFFF) return 0;

    *codepoint = value;
    return length;
}

void Append(std::string& out, u32 codepoint) {
    if (codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
        codepoint = 0xFFFD;
    }

    if (codepoint < 0x80) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

usize Length(std::string_view s) noexcept {
    usize count = 0;
    usize i = 0;
    while (i < s.size()) {
        u32 cp = 0;
        const usize used = Decode(s.substr(i), &cp);
        i += (used == 0) ? 1 : used;
        ++count;
    }
    return count;
}

bool IsValid(std::string_view s) noexcept {
    usize i = 0;
    while (i < s.size()) {
        u32 cp = 0;
        const usize used = Decode(s.substr(i), &cp);
        if (used == 0) return false;
        i += used;
    }
    return true;
}

} // namespace utf8
} // namespace eva
