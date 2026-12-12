#pragma once

// ---- 控制台渲染（M5.3 / F5-07）----------------------------------------------
//
// 一块压在画面底部的半透明面板：上面是输出（可滚动），最下面一行是输入行 + 闪烁光标。
//
// 它是 Console 的**只读视图**：不执行命令、不改输入行、不记历史。
// 唯一的自有状态是"滚动位置"——那是"看到哪一行"，纯呈现问题，
// Console 不需要知道（Console 只负责"有哪些行"）。
//
// 为什么单独一个类，而不是塞进 Console 或做成 Layer：
//   - 塞进 Console：那个文件就变成"逻辑 + 绘制"混合体，逻辑测试得连带拉进渲染依赖；
//   - 做成 Layer：draw call 统计在使用方的 renderer 里，Layer 拿不到；
//     而且它必须画在游戏层**之后**，做成 Layer 就得靠层顺序约定，容易踩坑。
// 所以走 DebugOverlay 的同一套做法：谁想画谁调用，自己 BeginScene/EndScene。
//
// ---- 为什么必须用中文字体 ----
// 内置 pixel8 只有 95 个 ASCII 字形，而控制台输出里全是中文（"未知命令"、
// "2 个匹配"、help 的命令说明）。用 pixel8 会整段丢字，看起来像"命令没反应"。
// 这里只借用 FontData/ITexture，不负责加载——调用方通常已经有 yahei16 那一份。
//
// ---- 布局策略：自下而上 ----
// 面板里放得下几行取决于字体行高、屏幕高度和**每行折行后的实际高度**，
// 写死"显示 N 行"一定会出错。所以从最新一条往前量，量到放不下为止，
// 再把量过的按顺序从上往下画。好处是长命令的输出折行时自动少显示几行，
// 不需要维护"视觉行"和"输出行"两套计数。
//
// 已知取舍：没有裁剪（IRenderer2D 没有 scissor），所以**单条**折行后比
// 整个输出区还高的极端文本会顶出面板上沿。实际命令输出不会有这么长；
// 真遇到了再加裁剪，别为此提前引入 stencil 状态。

#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/TextRenderer.h"
#include "render/Camera2D.h"

namespace eva {

class Console;
class FontData;
class IRenderer2D;
class ITexture;

class ConsoleRenderer {
public:
    // 层级：DebugDraw 是 250/252，控制台必须在所有调试图形之上。
    static constexpr u8 kPanelLayer = 253;
    static constexpr u8 kTextLayer = 254;

    // 面板占屏幕高度的比例。320×240 + 16px 字（行高 21px）大约是
    // 7 行可见：够看一条命令的结果，更早的靠滚动。
    static constexpr float kPanelFillRatio = 0.66f;

    // 面板不透明度。与 DebugOverlay 同一条教训：压在亮画面上时 alpha 低于 0.9
    // 会透出底层内容，浅色字与背景糊成一团，读数出错。控制台里全是文本，
    // 这一条比 HUD 更要紧。
    //
    // 实机量过：alpha=0.92 时，底下的游戏背景 (14,20,32) 在面板内变成 (1,2,3)、
    // 挡板 (217,242,217) 变成 (17,19,17)——数字对得上，但 Pong 底部的操作提示
    // 正好压在输入行后面，仍能认出字形。0.95 后降到 (5,6,8)，安静了。
    // 这就是 DebugOverlay 里"0.9 还不够、0.95 才干净"的同一条结论。
    static constexpr float kPanelAlpha = 0.95f;

    // 内边距、光标宽度、光标与文本的间隙（像素）。
    static constexpr float kPadding = 4.0f;
    static constexpr float kCursorWidth = 2.0f;
    static constexpr float kCursorGap = 1.0f;

    // 最近一次 Draw 的几何结果。给单测和排查用——同上，不参与渲染。
    struct Layout {
        glm::vec4 panel{0.0f, 0.0f, 0.0f, 0.0f}; // x, y, w, h（屏幕坐标，y 向下）
        usize visibleLines = 0;                  // 实际画出来的输出行数
        int scrollOffset = 0;                    // 往回翻了多少条输出
        bool inputVisible = false;
        float cursorAlpha = 0.0f;
        float lineHeight = 0.0f;
    };

    ConsoleRenderer() = default;
    ~ConsoleRenderer();

    ConsoleRenderer(const ConsoleRenderer&) = delete;
    ConsoleRenderer& operator=(const ConsoleRenderer&) = delete;

    // 借用字体与图集，所有权不转移。字体必须是含中文的那套（见头注释）。
    bool Init(const FontData& font, const ITexture* atlas);

    [[nodiscard]] bool IsReady() const noexcept { return m_Text.IsReady(); }

    // 每帧调用（控制台关闭时是空操作，可以无条件调）。
    // timeSeconds 只用于光标闪烁相位，直接传引擎的运行时间即可。
    void Draw(IRenderer2D& renderer, const Console& console, const Extent2D& renderSize,
              float timeSeconds);

    // ---- 滚动 ----
    // deltaLines > 0 = 往回翻（看更旧的）。
    //
    // totalLines 由调用方给（Console::OutputLines().size()）：上限要立刻夹住，
    // 不然连按 PageUp 会把偏移堆到几百，得等下一次 Draw 才回落——
    // 中间按 PageDown 就有很长一段"按了没反应"。
    void ScrollLines(int deltaLines, usize totalLines);
    void ScrollToBottom() noexcept { m_ScrollOffset = 0; }

    [[nodiscard]] int ScrollOffset() const noexcept { return m_ScrollOffset; }
    [[nodiscard]] const Layout& LastLayout() const noexcept { return m_Last; }

private:
    [[nodiscard]] float LineHeight() const noexcept;

    TextRenderer m_Text;
    Camera2D m_Camera;

    // 0 = 跟在最新一条，>0 = 往回翻了这么多条。
    int m_ScrollOffset = 0;

    Layout m_Last;
};

} // namespace eva
