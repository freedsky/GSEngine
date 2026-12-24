#pragma once

#include <optional>
#include <string_view>

#include "assets/FontData.h"

namespace gs {

// BMFont `.fnt`（text 格式）解析器。
//
// 只支持 text 格式，不支持 binary / XML——我们的烘焙工具就产出 text，
// 而且 text 能直接 diff、能肉眼看出字形数对不对。
//
// 解析是"宽容"的：缺 kerning 段、字段顺序不同、有多余字段都不影响；
// 但缺 common（拿不到 scaleW/scaleH）或没有任何 char 会被判为失败，
// 因为那样的字体画不出任何东西。
class BmFontLoader {
public:
    // 从文本解析。不做文件 IO，便于单测喂字符串。
    [[nodiscard]] static std::optional<FontData> Parse(std::string_view fntText);

    // 读文件并解析。relativePath 相对 assets/（例如 "fonts/gui/noto16.fnt"），
    // 绝对路径按原样使用。成功后 PagePath 会被填成同目录下的图集路径。
    [[nodiscard]] static std::optional<FontData> LoadFromFile(std::string_view relativePath);
};

} // namespace gs
