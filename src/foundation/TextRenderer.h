#pragma once

#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "assets/FontData.h"
#include "core/Types.h"

namespace eva {

class IRenderer2D;
class ITexture;

enum class TextAlign : u8 {
    Left = 0,
    Center = 1,
    Right = 2,
};

// 一次文本绘制的样式。默认值就是"左上角起、1 倍、白色、不换行"。
struct TextStyle {
    glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};

    // 只支持整数倍。非整数倍会让字形落在半像素上，NEAREST 采样后横竖笔画粗细不均。
    float scale = 1.0f;

    TextAlign align = TextAlign::Left;

    // 自动换行宽度（像素）。<= 0 表示不换行，只在 '\n' 处断。
    float wrapWidth = 0.0f;

    // 打字机效果：只画前 N 个码位，-1 表示全部。
    // 注意计数单位是**码位**，所以"你好"是 2 个，不是 6 个字节。
    int visibleChars = -1;

    // 覆盖层请显式给一个较高的 layer（例如 1000+）。
    // **没有 order 字段**：一次绘制的每个字形都要占一个 order，区间由渲染器的
    // AllocateOrderRange 统一分配（见 .cpp 里的说明）。调用方自己填 order 的话，
    // 两处各自从 0 开始就会撞在一起，按纹理切批后 draw call 成倍膨胀。
    u8 layer = 0;
};

struct TextMetrics {
    glm::vec2 size{0.0f, 0.0f}; // 文本块的像素宽高
    int lineCount = 0;
};

// 位图文本渲染器：把 UTF-8 字符串排成一串 Sprite 交给 IRenderer2D。
//
// 不做的事（有意为之）：
//   - 不做富文本（颜色/字号的局部变化）。逐字染色留给 M3.6 之后的富文本层；
//   - 只做**行首禁则**（标点悬挂，见 .cpp 里的 IsForbiddenAtLineStart），
//     不做行尾禁则（"（《"不能留在行尾）和标点挤压——那是专业排版软件的量级；
//   - 不持有字体与纹理的所有权，只借用指针，生命周期由调用方保证。
//
// 坐标系：传入的 topLeft 是**文本块左上角**的世界坐标，不是基线。
// 这与 Sprite 的"position 是中心"不同，排版在这里一次算清，调用方不用管。
class TextRenderer {
public:
    TextRenderer() = default;

    // 绑定字体与图集纹理。两者都非空才算就绪。
    // 传 nullptr 可以解绑（例如切换场景时）。
    bool SetFont(const FontData* font, const ITexture* texture);

    [[nodiscard]] bool IsReady() const noexcept {
        return m_Font != nullptr && m_Texture != nullptr;
    }
    [[nodiscard]] const FontData* Font() const noexcept { return m_Font; }

    // 测量：返回文本块的像素尺寸与行数。不受 visibleChars 影响
    // （打字机效果不应该让对话框尺寸跳动）。
    TextMetrics Measure(std::string_view utf8Text, const TextStyle& style = {});

    // 绘制。topLeft 是文本块左上角。
    TextRenderer& Draw(IRenderer2D& renderer, std::string_view utf8Text,
                       const glm::vec2& topLeft, const TextStyle& style = {});

private:
    struct PlacedGlyph {
        const Glyph* glyph = nullptr;
        glm::vec2 topLeft{0.0f, 0.0f}; // 相对文本块左上角
    };

    struct LineRange {
        usize begin = 0; // m_Codepoints 的下标
        usize end = 0;
        float width = 0.0f;
    };

    // 排版：解码 → 切行 → 定位，结果写进 m_Placed / m_Lines。
    TextMetrics Layout(std::string_view utf8Text, const TextStyle& style, bool applyVisibleChars);

    const FontData* m_Font = nullptr;
    const ITexture* m_Texture = nullptr;

    // 复用缓冲，避免每帧为几百个字重新分配。
    std::vector<u32> m_Codepoints;
    std::vector<PlacedGlyph> m_Placed;
    std::vector<LineRange> m_Lines;
};

} // namespace eva
