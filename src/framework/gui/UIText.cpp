#include "framework/gui/UIText.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_set>

#include "core/Log.h"
#include "core/Utf8.h"
#include "framework/Components.h"
#include "framework/gui/GuiRender.h"
#include "render/Renderer2D.h"

namespace gs::gui {
namespace {

constexpr u32 kFallbackBoxCodepoint = 0x25A1; // □

const char* AlignToString(TextAlign align) noexcept {
    switch (align) {
    case TextAlign::Center:
        return "center";
    case TextAlign::Right:
        return "right";
    case TextAlign::Left:
    default:
        return "left";
    }
}

bool ParseAlign(std::string_view text, TextAlign& out) noexcept {
    if (text == "left") {
        out = TextAlign::Left;
        return true;
    }
    if (text == "center") {
        out = TextAlign::Center;
        return true;
    }
    if (text == "right") {
        out = TextAlign::Right;
        return true;
    }
    return false;
}

void WarnMissingOnce(std::string_view fontPath, u32 codepoint) {
    static std::unordered_set<std::string> s_Logged;
    std::string key(fontPath);
    key.push_back('#');
    key += std::to_string(codepoint);
    if (!s_Logged.emplace(std::move(key)).second) {
        return;
    }
    char hex[16] = {};
    std::snprintf(hex, sizeof(hex), "U+%04X", static_cast<unsigned>(codepoint));
    GS_LOG_WARN("UIText: 字体 '{}' 缺少字形 {}，已用 □ 占位", fontPath, hex);
}

// 把字体里缺少的码位替换成 □；没有缺字/坏字节时直接返回原串（零拷贝）。
std::string_view ResolveDrawText(const FontData& font, std::string_view fontPath,
                                 std::string_view text) {
    thread_local std::string s_Buffer;
    bool changed = false;

    usize i = 0;
    while (i < text.size()) {
        u32 cp = 0;
        const usize used = utf8::Decode(text.substr(i), &cp);
        if (used == 0) {
            if (!changed) {
                s_Buffer.assign(text.substr(0, i));
                changed = true;
            }
            ++i; // 与 TextRenderer 一致：非法字节跳过 1 字节
            continue;
        }
        if (cp == '\n') {
            if (changed) {
                s_Buffer.push_back('\n');
            }
            i += used;
            continue;
        }
        if (cp == '\r') {
            if (!changed) {
                s_Buffer.assign(text.substr(0, i));
                changed = true;
            }
            i += used;
            continue;
        }
        if (font.Get(cp) != nullptr) {
            if (changed) {
                utf8::Append(s_Buffer, cp);
            }
            i += used;
            continue;
        }
        if (!changed) {
            s_Buffer.assign(text.substr(0, i));
            changed = true;
        }
        WarnMissingOnce(fontPath, cp);
        if (font.Get(kFallbackBoxCodepoint) != nullptr) {
            utf8::Append(s_Buffer, kFallbackBoxCodepoint);
        }
        i += used;
    }

    return changed ? std::string_view(s_Buffer) : text;
}

} // namespace

void UIText::Draw(GuiRenderContext& ctx, const Rect& rect) const {
    if (ctx.renderer == nullptr || ctx.textRenderer == nullptr || rect.IsEmpty() || text.empty()) {
        return;
    }
    if (font == nullptr || fontTexture == nullptr || !font->IsValid()) {
        return;
    }
    if (!ctx.EnsureFont(font, fontTexture)) {
        return;
    }

    const int pixelSize = font->PixelSize();
    float scale = (pixelSize > 0 && size > 0.0f) ? (size / static_cast<float>(pixelSize)) : 1.0f;
    if (scale <= 0.0f) {
        scale = 1.0f;
    }

    TextStyle style;
    style.color = color * ctx.tint;
    style.scale = scale;
    style.align = align;
    style.layer = ctx.layer;
    // 以矩形宽度作为换行/对齐参考宽度：center/right 才能真正相对矩形居中/右对齐，
    // 超宽文本也会在矩形内换行而不是溢出。
    style.wrapWidth = rect.width > 0.0f ? rect.width : 0.0f;

    const std::string_view drawText = ResolveDrawText(*font, fontPath, text);
    ctx.textRenderer->Draw(*ctx.renderer, drawText, glm::vec2{rect.x, rect.y}, style);
}

void UIText::ToJson(nlohmann::json& out) const {
    UGraphic::ToJson(out);
    out["text"] = text;
    out["font"] = fontPath;
    if (!fontRef.id.empty()) {
        out["asset"] = fontRef.id;
    }
    out["size"] = size;
    out["align"] = AlignToString(align);
}

bool UIText::FromJson(const nlohmann::json& in) {
    if (!UGraphic::FromJson(in)) {
        return false;
    }
    component_detail::ReadString(in, "text", text);
    component_detail::ReadString(in, "font", fontPath);
    component_detail::ReadString(in, "asset", fontRef.id);
    component_detail::ReadFloat(in, "size", size);
    if (const auto it = in.find("align"); it != in.end() && it->is_string()) {
        TextAlign parsed = align;
        if (ParseAlign(it->get<std::string>(), parsed)) {
            align = parsed;
        }
    }
    return true;
}

} // namespace gs::gui
