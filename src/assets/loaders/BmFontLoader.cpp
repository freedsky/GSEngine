#include "assets/loaders/BmFontLoader.h"

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "platform/FileSystem.h"

#include <array>
#include <charconv>
#include <string>
#include <vector>

namespace eva {
namespace {

constexpr usize kMaxAttrs = 20;
using AttrList = std::array<std::pair<std::string_view, std::string_view>, kMaxAttrs>;

// 与 TextureAtlas 同一套判断：含 ':'（盘符）或以 '/' 开头视为绝对路径。
bool IsAbsolutePath(std::string_view p) {
    return !p.empty() && (p.front() == '/' || p.find(':') != std::string_view::npos);
}

// 把一行 "key=value key2="value with space"" 拆成键值对。
// 值有两种形式：带引号（内部可含空格）与不带引号（到空白为止）。
// 行首标签（info/common/char...）由调用方先剥掉。
void ParseAttrs(std::string_view line, AttrList* out, usize* count) {
    *count = 0;
    usize i = 0;
    const usize n = line.size();

    while (i < n && *count < kMaxAttrs) {
        while (i < n && (line[i] == ' ' || line[i] == '\t')) ++i;
        if (i >= n) break;

        const usize keyStart = i;
        while (i < n && line[i] != '=' && line[i] != ' ') ++i;
        if (i >= n) break;

        const std::string_view key = line.substr(keyStart, i - keyStart);
        if (line[i] != '=') continue; // 不是 key=value，跳过这个词（下一轮会越过空格）

        ++i; // 越过 '='
        if (i > n) break;

        std::string_view value;
        if (i < n && line[i] == '"') {
            ++i;
            const usize valueStart = i;
            while (i < n && line[i] != '"') ++i;
            value = line.substr(valueStart, i - valueStart);
            if (i < n) ++i; // 越过收尾引号
        } else {
            const usize valueStart = i;
            while (i < n && line[i] != ' ') ++i;
            value = line.substr(valueStart, i - valueStart);
        }
        (*out)[(*count)++] = {key, value};
    }
}

std::string_view Attr(const AttrList& attrs, usize count, std::string_view key) {
    for (usize i = 0; i < count; ++i) {
        if (attrs[i].first == key) return attrs[i].second;
    }
    return {};
}

int AttrInt(const AttrList& attrs, usize count, std::string_view key, int fallback) {
    const std::string_view v = Attr(attrs, count, key);
    if (v.empty()) return fallback;
    int value = 0;
    const auto result = std::from_chars(v.data(), v.data() + v.size(), value);
    if (result.ec != std::errc{}) return fallback;
    return value;
}

bool AttrBool(const AttrList& attrs, usize count, std::string_view key, bool fallback) {
    const std::string_view v = Attr(attrs, count, key);
    if (v.empty()) return fallback;
    return v != "0";
}

// 先把 char 行原样收下来，等解析完 common 拿到 scaleW/scaleH 再算 UV。
// 这样即使 char 出现在 common 之前（非标准但合法）也能正确解析。
struct RawChar {
    int id = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int offsetX = 0;
    int offsetY = 0;
    int advance = 0;
};

constexpr bool IsBlank(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

} // namespace

std::optional<FontData> BmFontLoader::Parse(std::string_view fntText) {
    if (fntText.empty()) {
        EVA_LOG_ERROR("BmFontLoader: 文本为空");
        return std::nullopt;
    }

    FontData font;
    std::vector<RawChar> rawChars;
    int scaleW = 0;
    int scaleH = 0;
    bool hasCommon = false;

    usize pos = 0;
    while (pos < fntText.size()) {
        usize eol = fntText.find('\n', pos);
        const bool atEnd = (eol == std::string_view::npos);
        if (atEnd) eol = fntText.size();

        std::string_view line = fntText.substr(pos, eol - pos);
        pos = atEnd ? fntText.size() : eol + 1;

        while (!line.empty() && IsBlank(line.front())) line.remove_prefix(1);
        while (!line.empty() && IsBlank(line.back())) line.remove_suffix(1);
        if (line.empty()) continue;

        const usize spacePos = line.find_first_of(" \t");
        const std::string_view tag = (spacePos == std::string_view::npos)
                                         ? line
                                         : line.substr(0, spacePos);
        const std::string_view rest = (spacePos == std::string_view::npos)
                                          ? std::string_view{}
                                          : line.substr(spacePos + 1);

        AttrList attrs{};
        usize count = 0;
        ParseAttrs(rest, &attrs, &count);

        if (tag == "info") {
            font.m_Face = std::string(Attr(attrs, count, "face"));
            font.m_PixelSize = AttrInt(attrs, count, "size", 0);
            font.m_Smooth = AttrBool(attrs, count, "smooth", false);
        } else if (tag == "common") {
            font.m_LineHeight = AttrInt(attrs, count, "lineHeight", 0);
            font.m_Base = AttrInt(attrs, count, "base", 0);
            scaleW = AttrInt(attrs, count, "scaleW", 0);
            scaleH = AttrInt(attrs, count, "scaleH", 0);
            hasCommon = true;
        } else if (tag == "page") {
            // 只取第一页。多页图集留到真正需要时再做（当前烘焙工具只出单页）。
            if (AttrInt(attrs, count, "id", 0) == 0 && font.m_PageFile.empty()) {
                font.m_PageFile = std::string(Attr(attrs, count, "file"));
            }
        } else if (tag == "char") {
            RawChar c;
            c.id = AttrInt(attrs, count, "id", -1);
            c.x = AttrInt(attrs, count, "x", 0);
            c.y = AttrInt(attrs, count, "y", 0);
            c.width = AttrInt(attrs, count, "width", 0);
            c.height = AttrInt(attrs, count, "height", 0);
            c.offsetX = AttrInt(attrs, count, "xoffset", 0);
            c.offsetY = AttrInt(attrs, count, "yoffset", 0);
            c.advance = AttrInt(attrs, count, "xadvance", 0);
            if (c.id >= 0) rawChars.push_back(c);
        } else if (tag == "kerning") {
            const int first = AttrInt(attrs, count, "first", -1);
            const int second = AttrInt(attrs, count, "second", -1);
            const int amount = AttrInt(attrs, count, "amount", 0);
            if (first >= 0 && second >= 0 && amount != 0) {
                const u64 key = (static_cast<u64>(first) << 32) | static_cast<u64>(second);
                font.m_Kernings[key] = amount;
            }
        }
        // "chars count=" / "kernings count=" 只是统计信息，真实数量以 char 行为准。
    }

    if (!hasCommon || scaleW <= 0 || scaleH <= 0) {
        EVA_LOG_ERROR("BmFontLoader: 缺少 common 段或 scaleW/scaleH 无效（{}x{}）", scaleW, scaleH);
        return std::nullopt;
    }
    if (rawChars.empty()) {
        EVA_LOG_ERROR("BmFontLoader: 没有任何 char 行");
        return std::nullopt;
    }
    if (font.m_LineHeight <= 0) {
        EVA_LOG_ERROR("BmFontLoader: lineHeight 无效（{}）", font.m_LineHeight);
        return std::nullopt;
    }

    font.m_AtlasSize = Extent2D{scaleW, scaleH};

    const float invW = 1.0f / static_cast<float>(scaleW);
    const float invH = 1.0f / static_cast<float>(scaleH);

    font.m_Glyphs.reserve(rawChars.size());
    for (const RawChar& c : rawChars) {
        Glyph g;
        g.id = static_cast<u32>(c.id);
        g.size = Extent2D{c.width, c.height};
        g.offsetX = c.offsetX;
        g.offsetY = c.offsetY;
        g.advance = c.advance;
        if (c.width > 0 && c.height > 0) {
            g.uv = Rect{static_cast<float>(c.x) * invW, static_cast<float>(c.y) * invH,
                        static_cast<float>(c.width) * invW, static_cast<float>(c.height) * invH};
        }
        // 重复 id 时后者覆盖前者：烘焙工具不会产出重复，但外部 .fnt 可能。
        font.m_Glyphs[g.id] = g;
    }

    return font;
}

std::optional<FontData> BmFontLoader::LoadFromFile(std::string_view relativePath) {
    const std::string resolved =
        IsAbsolutePath(relativePath) ? std::string(relativePath) : AssetPaths::PathOf(relativePath);
    if (resolved.empty()) {
        EVA_LOG_ERROR("BmFontLoader: 资源根不可用，无法加载 {}", relativePath);
        return std::nullopt;
    }

    const auto text = FileSystem::ReadText(resolved);
    if (!text) return std::nullopt; // ReadText 已记录路径与失败原因

    auto font = Parse(*text);
    if (!font) return std::nullopt;

    // 图集与 .fnt 同目录：PagePath = .fnt 所在目录 + page file。
    // 这样调用方拿 PagePath 直接丢给 ResourceManager::LoadTexture 就行，
    // 不需要自己拼路径，也就不会出现"图集和描述文件找的不是同一个目录"这种错。
    if (!font->m_PageFile.empty()) {
        const usize slash = relativePath.find_last_of('/');
        const std::string dir = (slash == std::string_view::npos)
                                    ? std::string()
                                    : std::string(relativePath.substr(0, slash + 1));
        font->m_PagePath = dir + font->m_PageFile;
    }

    return font;
}

} // namespace eva
