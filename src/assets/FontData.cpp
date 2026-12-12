#include "assets/FontData.h"

namespace eva {

const Glyph* FontData::Get(u32 codepoint) const noexcept {
    const auto it = m_Glyphs.find(codepoint);
    return (it == m_Glyphs.end()) ? nullptr : &it->second;
}

int FontData::Kerning(u32 first, u32 second) const noexcept {
    const u64 key = (static_cast<u64>(first) << 32) | static_cast<u64>(second);
    const auto it = m_Kernings.find(key);
    return (it == m_Kernings.end()) ? 0 : it->second;
}

} // namespace eva
