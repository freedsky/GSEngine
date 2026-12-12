#include "foundation/ConsoleRenderer.h"

#include <algorithm>

#include "core/Log.h"
#include "foundation/Console.h"
#include "render/Renderer2D.h" // DrawQuad/BeginScene 的完整定义（头里只有前向声明）

namespace eva {
namespace {

// 输出文本：偏冷的浅灰。纯白在深色面板上过亮，长时间看会刺眼。
constexpr glm::vec4 kOutputColor{0.82f, 0.86f, 0.88f, 1.0f};

// 命令回显（Console::Submit 打的 "> cmd"）：淡绿，和结果区分开。
// 判断依据只有行首的 "> "——约定写在 Console::Submit 里，两边必须一致。
constexpr glm::vec4 kEchoColor{0.55f, 0.95f, 0.65f, 1.0f};

constexpr glm::vec4 kInputColor{1.0f, 1.0f, 1.0f, 1.0f};
constexpr glm::vec4 kPanelColor{0.0f, 0.0f, 0.0f, ConsoleRenderer::kPanelAlpha};
constexpr glm::vec4 kBorderColor{0.35f, 0.40f, 0.45f, 1.0f};
constexpr glm::vec4 kCursorColor{0.85f, 1.0f, 0.85f, 1.0f};

bool IsEchoLine(const std::string& line) noexcept {
    return line.size() >= 2 && line[0] == '>' && line[1] == ' ';
}

} // namespace

ConsoleRenderer::~ConsoleRenderer() {
    // 和 DebugOverlay 一样：解绑借来的指针，销毁顺序不由我们控制。
    m_Text.SetFont(nullptr, nullptr);
}

bool ConsoleRenderer::Init(const FontData& font, const ITexture* atlas) {
    if (!m_Text.SetFont(&font, atlas)) {
        EVA_LOG_ERROR("ConsoleRenderer: 字体或图集无效，控制台无法显示");
        return false;
    }

    // 字形数是个有用的自检：pixel8 只有 95 个（无中文），
    // 有人把它传进来时，这行日志能立刻解释"为什么中文不显示"。
    EVA_LOG_INFO("ConsoleRenderer: 已就绪 | 字形 {} 个 | 行高 {}", font.GlyphCount(),
                 font.LineHeight());
    return true;
}

float ConsoleRenderer::LineHeight() const noexcept {
    const FontData* font = m_Text.Font();
    return (font != nullptr) ? static_cast<float>(font->LineHeight()) : 0.0f;
}

void ConsoleRenderer::ScrollLines(int deltaLines, usize totalLines) {
    const int total = static_cast<int>(totalLines);

    // 上限 = 留一条可见即可。往更严的方向夹没有意义：
    // 真正能显示几行取决于折行高度，那是 Draw 才知道的事；
    // 这里只保证"不会翻到空白"。
    const int maxOffset = std::max(0, total - 1);

    m_ScrollOffset += deltaLines;
    m_ScrollOffset = std::clamp(m_ScrollOffset, 0, maxOffset);
}

void ConsoleRenderer::Draw(IRenderer2D& renderer, const Console& console,
                           const Extent2D& renderSize, float timeSeconds) {
    m_Last = Layout{};

    if (!m_Text.IsReady() || !console.IsOpen()) {
        return; // 关着的时候一次 draw call 都不发
    }
    if (renderSize.width <= 0 || renderSize.height <= 0) {
        return;
    }

    const float screenW = static_cast<float>(renderSize.width);
    const float screenH = static_cast<float>(renderSize.height);
    const float lineHeight = LineHeight();
    if (lineHeight <= 0.0f) {
        return;
    }

    // ---- 面板几何 ----
    float panelH = screenH * kPanelFillRatio;
    // 至少放得下"两行输出 + 一行输入"，否则小窗口下面板会退化成一条缝
    const float minPanelH = lineHeight * 3.0f + kPadding * 2.0f;
    panelH = std::min(std::max(panelH, minPanelH), screenH);
    const float panelY = screenH - panelH;

    const float outputTop = panelY + kPadding;
    const float inputTop = panelY + panelH - kPadding - lineHeight;
    const float availableH = std::max(inputTop - outputTop, 0.0f);
    const float wrapWidth = std::max(screenW - kPadding * 2.0f, lineHeight);

    // ---- 相机：1:1 屏幕坐标 ----
    m_Camera.SetViewport(renderSize);
    m_Camera.SetPosition({screenW * 0.5f, screenH * 0.5f});
    m_Camera.SetZoom(1.0f);

    // ---- 样式 ----
    TextStyle outputStyle;
    outputStyle.color = kOutputColor;
    outputStyle.layer = kTextLayer;
    outputStyle.wrapWidth = wrapWidth;

    TextStyle echoStyle = outputStyle;
    echoStyle.color = kEchoColor;

    TextStyle inputStyle = outputStyle;
    inputStyle.color = kInputColor;
    // 输入行不折行：折了之后光标位置要跟着换行算，而输入行本来就短。
    // 超宽时右侧被画面裁掉（没有 scissor，也不会画到面板外）。
    inputStyle.wrapWidth = 0.0f;

    // ---- 自下而上挑出放得下的输出行 ----
    const std::vector<std::string>& lines = console.OutputLines();
    const int total = static_cast<int>(lines.size());
    if (m_ScrollOffset > std::max(0, total - 1)) {
        m_ScrollOffset = std::max(0, total - 1); // 输出被清空过（clear 命令）
    }
    const int newest = total - m_ScrollOffset; // 开区间上界

    struct PlacedLine {
        const std::string* text = nullptr;
        float height = 0.0f;
        bool echo = false;
    };
    std::vector<PlacedLine> placed;
    float usedH = 0.0f;

    for (int i = newest - 1; i >= 0; --i) {
        const std::string& line = lines[static_cast<usize>(i)];
        const bool echo = IsEchoLine(line);
        const float h = m_Text.Measure(line, echo ? echoStyle : outputStyle).size.y;

        // 第一条无论如何都放（哪怕比整个输出区还高），否则面板会空着，
        // 看起来像"命令没输出"；这是比"顶出上沿"更糟的错觉。
        if (!placed.empty() && usedH + h > availableH) {
            break;
        }
        placed.push_back(PlacedLine{&line, h, echo});
        usedH += h;
        if (usedH >= availableH) {
            break;
        }
    }

    // ---- 绘制 ----
    renderer.BeginScene(m_Camera);

    renderer.DrawQuad({screenW * 0.5f, panelY + panelH * 0.5f}, {screenW, panelH}, kPanelColor,
                      kPanelLayer, 0);
    // 上沿与输入区分隔线：面板压在亮画面上时，没有边线就看不出边界在哪
    renderer.DrawQuad({screenW * 0.5f, panelY + 0.5f}, {screenW, 1.0f}, kBorderColor, kTextLayer, 0);
    renderer.DrawQuad({screenW * 0.5f, inputTop - kPadding * 0.5f}, {screenW, 1.0f}, kBorderColor,
                      kTextLayer, 0);

    // placed 是"新 → 旧"，画的时候要倒过来，让最旧的在最上面
    float y = inputTop - usedH;
    for (auto it = placed.rbegin(); it != placed.rend(); ++it) {
        m_Text.Draw(renderer, *it->text, {kPadding, y}, it->echo ? echoStyle : outputStyle);
        y += it->height;
    }

    // ---- 输入行 ----
    const std::string prompt = "> " + console.Input();
    m_Text.Draw(renderer, prompt, {kPadding, inputTop}, inputStyle);

    // ---- 光标 ----
    // 位置跟着文本量出来，不能用"每字符固定宽度"估算：中英文混排时宽度不一样。
    const float cursorAlpha = console.CursorAlpha(timeSeconds);
    const float cursorX = kPadding + m_Text.Measure(prompt, inputStyle).size.x + kCursorGap;
    const float cursorH = std::max(lineHeight - 4.0f, 2.0f);
    renderer.DrawQuad({cursorX + kCursorWidth * 0.5f, inputTop + lineHeight * 0.5f},
                      {kCursorWidth, cursorH},
                      {kCursorColor.r, kCursorColor.g, kCursorColor.b, cursorAlpha}, kTextLayer, 0);

    renderer.EndScene();

    m_Last.panel = {0.0f, panelY, screenW, panelH};
    m_Last.visibleLines = placed.size();
    m_Last.scrollOffset = m_ScrollOffset;
    m_Last.inputVisible = true;
    m_Last.cursorAlpha = cursorAlpha;
    m_Last.lineHeight = lineHeight;
}

} // namespace eva
