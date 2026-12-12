#include "foundation/DebugOverlay.h"

#include "core/Log.h"
#include "render/Texture.h"

#include <format>

namespace eva {
namespace {

// 面板配色。偏绿的浅色在深色和浅色游戏画面上都还能读，
// 而纯白在雪地/亮背景上会糊掉。
constexpr glm::vec4 kTextColor{0.85f, 1.0f, 0.85f, 1.0f};

// 面板**必须接近不透明**（0.95，不是 0.55）。
//
// HUD 是压在任意画面上的，底下最常见的是纯白文字或亮场景。alpha 为 a 时，
// 透出来的亮度是 (1 - a) × 底层亮度：
//   0.55 → 剩 0.45，和 HUD 的浅绿字对比度相当，直接糊成一团（实机第一版就是这样）；
//   0.90 → 剩 0.10，深色底上白字会变成 (49,54,65) —— 约为背景的两倍亮，仍看得出虚影，
//          叠在 HUD 数字后面时会把 "323" 读成 "433"（实机第二版）；
//   0.95 → 剩 0.05，约 (37,42,54)，只是背景上一点点脏，不影响读数。
//
// 不要为了"看起来更透"把它调低：调试面板的可读性优先于观感。
constexpr glm::vec4 kPanelColor{0.0f, 0.0f, 0.0f, 0.95f};

// 文本块相对面板左上角的内边距；面板尺寸 = 文本尺寸 + 2 倍内边距。
constexpr float kPadding = 3.0f;

} // namespace

DebugOverlay::~DebugOverlay() {
    // 解绑借来的指针。销毁顺序不由我们控制（字体可能先于本对象消失），
    // 留一个指向已释放内存的指针迟早会踩到。
    m_Text.SetFont(nullptr, nullptr);
}

bool DebugOverlay::Init(const FontData& font, const ITexture* atlas) {
    if (!m_Text.SetFont(&font, atlas)) {
        EVA_LOG_ERROR("DebugOverlay: 字体或图集无效，调试面板不可用");
        return false;
    }

    // pixel8 只有 95 个 ASCII 字形。HUD 内容全是 ASCII，够用；
    // 真需要显示中文（比如关卡名）时再换成 yahei16。
    EVA_LOG_INFO("DebugOverlay: 已就绪 | 字形 {} 个 | 图集 {}x{}", font.GlyphCount(),
                 font.AtlasSize().width, font.AtlasSize().height);
    return true;
}

void DebugOverlay::Update(float deltaSeconds) {
    if (deltaSeconds <= 0.0f) {
        return; // 首帧或暂停：既不该拉低平均，也不该算出 inf
    }

    m_WindowSeconds += deltaSeconds;
    ++m_WindowFrames;
    if (m_WindowSeconds < kRefreshSeconds) {
        return;
    }

    // fps 用**帧数 ÷ 时间**，不是"瞬时 fps 的平均"。
    //
    // 后者看起来更直接，其实是错的：设帧间隔 d，瞬时 fps 是 1/d，
    // 它的算术平均 E[1/d] 恒 ≥ 1/E[d]（Jensen 不等式），抖动越大偏得越多。
    // 实机抓到的例子：帧间隔平均 3.1ms（真实 323 fps），
    // 瞬时值里有大量 1~2ms 的短帧，平均后报成 518 fps——比真实值高 60%。
    //
    // 用帧数除以时间就恒等于 1/平均帧间隔，和 Application 日志里的 fps 口径一致，
    // 而且 fps 与 ms 天然互为倒数，屏幕上两个数字不会互相矛盾。
    m_Fps = static_cast<float>(m_WindowFrames) / m_WindowSeconds;
    m_FrameMs = m_WindowSeconds * 1000.0f / static_cast<float>(m_WindowFrames);

    m_WindowSeconds = 0.0f;
    m_WindowFrames = 0;
    m_Dirty = true;
}

std::string DebugOverlay::FormatText(float fps, float frameMs, const Info& info) {
    std::string text;

    text += std::format("fps {:5.1f}  {:4.1f}ms\n", fps, frameMs);

    // 实体数跟 draw/quad 同一行：这三个数是"这一帧干了多少活"的一组读数，
    // 分开放会让人在面板上来回找。quad 与 draw 的比值异常时，先看实体数有没有暴涨。
    text += std::format("draw {}  quad {}  ent {}\n", info.stats.drawCalls, info.stats.quadCount,
                        info.entityCount);
    text += std::format("view {}x{}  win {}x{}\n", info.renderSize.width,
                        info.renderSize.height, info.windowSize.width, info.windowSize.height);

    if (!info.audioValid) {
        text += "audio off";
    } else if (info.bgm.empty()) {
        text += std::format("sfx {}/{}  bgm -", info.sfxActive, info.sfxCapacity);
    } else {
        text += std::format("sfx {}/{}  bgm {}", info.sfxActive, info.sfxCapacity, info.bgm);
    }

    return text;
}

void DebugOverlay::RebuildText(const Info& info) {
    m_Lines = FormatText(m_Fps, m_FrameMs, info);
}

void DebugOverlay::Draw(IRenderer2D& renderer, const Info& info) {
    if (!m_Visible || !m_Text.IsReady()) {
        m_PanelSize = {0.0f, 0.0f}; // 没画就是 0：调用方据此把左上角让出来
        return;
    }

    // 只在新数字到位时重建文本；面板开着时每帧重建纯属浪费。
    if (m_Dirty || m_Lines.empty()) {
        RebuildText(info);
        m_Dirty = false;
    }

    // HUD 相机：视口 = 渲染目标，中心 = 视口中心，缩放 1。
    // 于是世界坐标 1:1 等于屏幕像素，(3,3) 就是离左上角 3 像素。
    m_Camera.SetViewport(info.renderSize);
    m_Camera.SetPosition({static_cast<float>(info.renderSize.width) * 0.5f,
                          static_cast<float>(info.renderSize.height) * 0.5f});
    m_Camera.SetZoom(1.0f);

    TextStyle style;
    style.color = kTextColor;
    style.layer = 1; // 面板底是 layer 0，文本必须压在它上面

    // 先量再画：面板尺寸跟着文本走，改一行内容不用手动调宽度。
    const TextMetrics metrics = m_Text.Measure(m_Lines, style);
    const glm::vec2 panel{metrics.size.x + kPadding * 2.0f, metrics.size.y + kPadding * 2.0f};
    m_PanelSize = panel;

    renderer.BeginScene(m_Camera);

    // DrawQuad 中心在 panel/2 —— 面板贴着 (0,0) 往右下长。
    renderer.DrawQuad({panel.x * 0.5f, panel.y * 0.5f}, panel, kPanelColor, /*layer=*/0,
                      /*order=*/0);
    m_Text.Draw(renderer, m_Lines, {kPadding, kPadding}, style);

    renderer.EndScene();
}

} // namespace eva
