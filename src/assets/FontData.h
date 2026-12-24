#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include "core/Types.h"

namespace gs {

class BmFontLoader;

// 字形。坐标与度量都是**像素**，与 `size`（字号）同一单位。
//
// offsetX/offsetY 是相对"光标所指的行左上角"的偏移（BMFont 的 xoffset/yoffset），
// 不是相对基线——这一点很容易搞错：BMFont 的 yoffset 从行顶算起，
// 而 stb_truetype 的 bitmap box 从基线算起，烘焙工具已经转换过了。
struct Glyph {
    u32 id = 0;            // Unicode 码位
    Rect uv{0.0f, 0.0f, 0.0f, 0.0f}; // 归一化到 0..1 的图集子矩形
    Extent2D size{0, 0};   // 像素宽高，0 表示不绘制（空格）
    int offsetX = 0;
    int offsetY = 0;
    int advance = 0;       // 画完后光标前进的像素数
};

// 一份位图字体的全部数据：度量 + 字形表 + 字距。
//
// 纯数据，不持有纹理。字体描述"哪个字形在图集的哪个位置"，
// 纹理由 ResourceManager 按路径持有——和 TextureAtlas 的分工完全一致。
//
// 不可变：只能由 BmFontLoader 构造，之后只读。这样 TextRenderer 可以放心缓存，
// 不必担心某帧字体被改了一半。
class FontData {
public:
    FontData() = default;

    // 找不到该码位返回 nullptr（不是返回 .notdef）。
    // 渲染侧遇到空指针时的策略由调用方决定：跳过、画方块、或换 fallback 字体。
    [[nodiscard]] const Glyph* Get(u32 codepoint) const noexcept;

    // 两个字之间的字距调整，单位像素。没有记录时返回 0。
    [[nodiscard]] int Kerning(u32 first, u32 second) const noexcept;

    [[nodiscard]] int PixelSize() const noexcept { return m_PixelSize; }
    [[nodiscard]] int LineHeight() const noexcept { return m_LineHeight; }
    [[nodiscard]] int Base() const noexcept { return m_Base; }
    [[nodiscard]] Extent2D AtlasSize() const noexcept { return m_AtlasSize; }
    [[nodiscard]] std::string_view Face() const noexcept { return m_Face; }
    [[nodiscard]] std::string_view PageFile() const noexcept { return m_PageFile; }

    // 图集图相对 assets/ 的路径（例如 "fonts/gui/noto16.png"），直接喂给
    // ResourceManager::LoadTexture。用 Parse 而非 LoadFromFile 构造时为空。
    [[nodiscard]] std::string_view PagePath() const noexcept { return m_PagePath; }

    // .fnt 的 smooth 标志：0 表示字形是二值化的硬边，采样必须 NEAREST。
    [[nodiscard]] bool Smooth() const noexcept { return m_Smooth; }

    [[nodiscard]] usize GlyphCount() const noexcept { return m_Glyphs.size(); }
    [[nodiscard]] usize KerningCount() const noexcept { return m_Kernings.size(); }

    // 至少有一个字形且有正的行高才算可用。
    [[nodiscard]] bool IsValid() const noexcept {
        return !m_Glyphs.empty() && m_LineHeight > 0;
    }

private:
    friend class BmFontLoader;

    std::string m_Face;
    std::string m_PageFile;
    std::string m_PagePath;
    int m_PixelSize = 0;
    int m_LineHeight = 0;
    int m_Base = 0;
    bool m_Smooth = false;
    Extent2D m_AtlasSize{0, 0};

    std::unordered_map<u32, Glyph> m_Glyphs;
    // 键 = (first << 32) | second。用一张表而不是嵌套 map：
    // 查询是排版内循环，要一次哈希。
    std::unordered_map<u64, int> m_Kernings;
};

} // namespace gs
