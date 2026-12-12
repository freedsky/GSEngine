#include "foundation/TextRenderer.h"

#include "core/Log.h"
#include "core/Utf8.h"
#include "render/Renderer2D.h"
#include "render/Sprite.h"

#include <algorithm>
#include <cmath>

namespace eva {
namespace {

// 行首禁则：这些字符不许出现在一行的开头。
//
// 中文排版的硬规矩——"你好，世界"被断成"你好" + "，世界"读起来是错的。
// 处理方式是**悬挂标点**：把标点留在上一行末尾，允许它稍微凸出右边界。
// 这也是 InDesign / Word 日文排版的做法，比"标点单独换行"或"把前一个字也拖下来"都好：
//   - 单独换行 → 行首一个孤零零的逗号，最丑
//   - 拖前一个字 → 上一行凭空少一个字，右边参差不齐
bool IsForbiddenAtLineStart(u32 cp) {
    switch (cp) {
    // 全角标点
    case 0xFF0C: // ，
    case 0x3002: // 。
    case 0x3001: // 、
    case 0xFF1B: // ；
    case 0xFF1A: // ：
    case 0xFF1F: // ？
    case 0xFF01: // ！
    case 0xFF1E: // ＞
    case 0xFF09: // ）
    case 0x300B: // 》
    case 0x3009: // 〉
    case 0x300D: // 」
    case 0x300F: // 』
    case 0x3011: // 】
    case 0x3015: // 〕
    case 0x201D: // ”
    case 0x2019: // ’
    case 0x2026: // …
    case 0x2014: // —
    case 0xFF5E: // ～
    case 0x00B7: // ·
    // 半角闭合符号同理
    case ',':
    case '.':
    case ';':
    case ':':
    case '?':
    case '!':
    case ')':
    case ']':
    case '}':
        return true;
    default:
        return false;
    }
}

} // namespace

bool TextRenderer::SetFont(const FontData* font, const ITexture* texture) {
    if (font == nullptr && texture == nullptr) {
        m_Font = nullptr;
        m_Texture = nullptr;
        return true; // 显式解绑
    }
    if (font == nullptr || texture == nullptr) {
        EVA_LOG_ERROR("TextRenderer::SetFont: 字体与图集纹理必须同时提供");
        return false;
    }
    if (!font->IsValid()) {
        EVA_LOG_ERROR("TextRenderer::SetFont: 字体数据无效（{} 个字形，lineHeight {}）",
                      font->GlyphCount(), font->LineHeight());
        return false;
    }
    m_Font = font;
    m_Texture = texture;
    return true;
}

TextMetrics TextRenderer::Layout(std::string_view utf8Text, const TextStyle& style,
                                 bool applyVisibleChars) {
    TextMetrics metrics;
    m_Codepoints.clear();
    m_Placed.clear();
    m_Lines.clear();

    if (m_Font == nullptr) return metrics;

    const float scale = (style.scale > 0.0f) ? style.scale : 1.0f;

    // ---- 1. UTF-8 解码 ----------------------------------------------------
    // 中文字一个字 3 字节，这里必须先变成码位，后面才能按字查表、按字断行。
    {
        usize i = 0;
        while (i < utf8Text.size()) {
            u32 cp = 0;
            const usize used = utf8::Decode(utf8Text.substr(i), &cp);
            if (used == 0) {
                ++i; // 非法字节：跳过 1 字节继续，不让一个坏字节毁掉整段文本
                continue;
            }
            m_Codepoints.push_back(cp);
            i += used;
        }
    }
    if (m_Codepoints.empty()) return metrics;

    // 缺字时按半个字号前进：既不重叠成一团，也不留下一个字的空洞。
    const float fallbackAdvance = static_cast<float>(m_Font->PixelSize()) * 0.5f * scale;
    const auto advanceOf = [this, scale, fallbackAdvance](u32 cp) -> float {
        const Glyph* g = m_Font->Get(cp);
        return g ? static_cast<float>(g->advance) * scale : fallbackAdvance;
    };

    // ---- 2. 切行 ----------------------------------------------------------
    //
    // 用"逐行扫描"而不是"边累加边断"：后者在需要回退（英文找空格、中文悬挂标点）时
    // 要重算已累加的宽度，逻辑容易绕错。这里每行线性扫一遍，断点定下来后统一算一次宽度。
    const float wrap = style.wrapWidth;
    constexpr usize kNoIndex = static_cast<usize>(-1);

    usize lineStart = 0;
    while (lineStart <= m_Codepoints.size()) {
        usize lineEnd = lineStart;
        usize lastSpace = kNoIndex;
        float width = 0.0f;

        // 尽量往右吃，直到超宽或撞上换行符
        while (lineEnd < m_Codepoints.size()) {
            const u32 cp = m_Codepoints[lineEnd];
            if (cp == '\n') break;

            const float adv = advanceOf(cp);
            if (wrap > 0.0f && width + adv > wrap && lineEnd > lineStart) break;
            width += adv;
            if (cp == ' ') lastSpace = lineEnd + 1;
            ++lineEnd;
        }

        // 只有"因为超宽被打断"才需要调整断点。
        // 自然结束（扫到文本末尾）或撞上 '\n' 时，这一行就是完整的，
        // 不能因为里面有空格就退回去——那会把 "A B" 这种单行文本劈成两行。
        const bool wrapped = (lineEnd < m_Codepoints.size()) && (m_Codepoints[lineEnd] != '\n');
        if (wrapped) {
            if (lastSpace != kNoIndex && lastSpace > lineStart && lastSpace < lineEnd) {
                // 英文：断在最后一个空格之后，单词不被劈开（空格留在上一行末尾）。
                lineEnd = lastSpace;
            } else {
                // 中文：没有空格可退，就地断；但若断点正好压在标点上，
                // 把标点悬挂到本行末尾，不让它成为下一行的第一个字。
                // 最多带 2 个：连续标点（如"……"）也不至于把行尾拉出去太远。
                usize guard = 0;
                while (lineEnd < m_Codepoints.size() && lineEnd > lineStart &&
                       IsForbiddenAtLineStart(m_Codepoints[lineEnd]) && guard < 2) {
                    ++lineEnd;
                    ++guard;
                }
            }
        }

        // 宽度连一个字都放不下时（wrap 比单字还窄）强行放一个，否则 lineStart 不前进会死循环。
        if (lineEnd == lineStart && lineEnd < m_Codepoints.size()) ++lineEnd;

        float lineWidth = 0.0f;
        for (usize j = lineStart; j < lineEnd; ++j) lineWidth += advanceOf(m_Codepoints[j]);
        m_Lines.push_back(LineRange{lineStart, lineEnd, lineWidth});

        if (lineEnd >= m_Codepoints.size()) break;

        if (m_Codepoints[lineEnd] == '\n') {
            lineStart = lineEnd + 1;
            if (lineStart >= m_Codepoints.size()) {
                // 文本以 '\n' 结尾：补一个空行，相当于光标停在下一行行首。
                m_Lines.push_back(LineRange{lineStart, lineStart, 0.0f});
                break;
            }
        } else {
            lineStart = lineEnd;
        }
    }

    float maxWidth = 0.0f;
    for (const LineRange& line : m_Lines) maxWidth = std::max(maxWidth, line.width);

    // ---- 3. 定位 ----------------------------------------------------------
    const float lineHeight = static_cast<float>(m_Font->LineHeight()) * scale;
    const int visibleLimit = applyVisibleChars ? style.visibleChars : -1;
    const float alignRef = (wrap > 0.0f) ? wrap : maxWidth;

    float y = 0.0f;
    for (const LineRange& line : m_Lines) {
        float x = 0.0f;
        switch (style.align) {
        case TextAlign::Center:
            x = (alignRef - line.width) * 0.5f;
            break;
        case TextAlign::Right:
            x = alignRef - line.width;
            break;
        case TextAlign::Left:
        default:
            x = 0.0f;
            break;
        }
        if (x < 0.0f) x = 0.0f; // 单行比容器还宽时不要往左溢出

        u32 previous = 0;
        for (usize k = line.begin; k < line.end; ++k) {
            // 打字机：超出可见范围的字符不排，但仍按完整文本算好的宽度对齐，
            // 所以逐字显示时已经出现的字不会左右跳。
            if (visibleLimit >= 0 && k >= static_cast<usize>(visibleLimit)) break;

            const u32 cp = m_Codepoints[k];
            const Glyph* glyph = m_Font->Get(cp);
            if (glyph == nullptr) {
                previous = 0;
                x += fallbackAdvance;
                continue;
            }

            if (previous != 0) {
                x += static_cast<float>(m_Font->Kerning(previous, cp)) * scale;
            }

            if (glyph->size.width > 0 && glyph->size.height > 0) {
                m_Placed.push_back(PlacedGlyph{
                    glyph, glm::vec2{x + static_cast<float>(glyph->offsetX) * scale,
                                     y + static_cast<float>(glyph->offsetY) * scale}});
            }
            x += static_cast<float>(glyph->advance) * scale;
            previous = cp;
        }
        y += lineHeight;
    }

    metrics.lineCount = static_cast<int>(m_Lines.size());
    metrics.size = glm::vec2{maxWidth, lineHeight * static_cast<float>(m_Lines.size())};
    return metrics;
}

TextMetrics TextRenderer::Measure(std::string_view utf8Text, const TextStyle& style) {
    if (!IsReady()) return TextMetrics{};
    return Layout(utf8Text, style, /*applyVisibleChars=*/false);
}

TextRenderer& TextRenderer::Draw(IRenderer2D& renderer, std::string_view utf8Text,
                                 const glm::vec2& topLeft, const TextStyle& style) {
    if (!IsReady()) return *this;

    Layout(utf8Text, style, /*applyVisibleChars=*/true);
    if (m_Placed.empty()) return *this;

    const float scale = (style.scale > 0.0f) ? style.scale : 1.0f;

    // 每个字形一个递增的 order，区间由渲染器统一分配。
    //
    // 为什么必须递增：排序键是 layer | order | textureSlot | y | sequence，
    // 而 y 取的是精灵**中心** y。同一行里 'A' 和小写字母的字形高度不同 →
    // 中心 y 不同 → 如果 order 相同，同行的字会按 y 被重新排列，文字乱序。
    // order 的优先级高于 y，递增就能压住这个效应。
    //
    // 为什么区间要由渲染器分配（而不是像以前那样从 style.order 起算）：
    // 两处独立的文本绘制（尤其是两套字体、两张图集）如果都从 0 开始，
    // 排序后每个 order 值下都同时出现两张纹理 → 按纹理反复切批 →
    // draw call 变成 "2 × 最长一次绘制的字数"（实机 HUD 上就是 draw=76、quad=229）。
    // 由渲染器分配后，两次绘制拿到互不重叠的区间，同图集的字自然连成一片。
    const auto count = static_cast<u16>(
        m_Placed.size() < 0xFFFFu ? m_Placed.size() : static_cast<std::size_t>(0xFFFFu));
    u16 order = renderer.AllocateOrderRange(count);

    for (const PlacedGlyph& placed : m_Placed) {
        const Glyph& glyph = *placed.glyph;
        const float w = static_cast<float>(glyph.size.width) * scale;
        const float h = static_cast<float>(glyph.size.height) * scale;

        // 对齐左上角而不是中心：宽度为奇数时中心会落在 .5 上，
        // NEAREST 采样会让整个字形偏半像素、笔画粗细不均。
        const float left = std::floor(topLeft.x + placed.topLeft.x);
        const float top = std::floor(topLeft.y + placed.topLeft.y);

        Sprite sprite;
        sprite.texture = m_Texture;
        sprite.uv = glyph.uv;
        sprite.size = glm::vec2{w, h};
        sprite.position = glm::vec2{left + w * 0.5f, top + h * 0.5f};
        sprite.tint = style.color;
        sprite.layer = style.layer;
        sprite.order = order;
        renderer.DrawSprite(sprite);

        ++order;
    }
    return *this;
}

} // namespace eva
