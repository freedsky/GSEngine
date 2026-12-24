#pragma once

// ---- 控制台层（M5.3）--------------------------------------------------------
//
// 一个 overlay：永远在栈顶，事件最先拿到，渲染最后画（所以压在所有画面之上）。
//
// 为什么做成 Layer，而不是让 Application 内置一个 Console：
//   - Application 是组合根，职责是创建服务 + 驱动主循环，不该认识"控制台"；
//   - overlay 的事件逆序分发天然满足"打开时游戏层收不到 OnEvent"，
//     Application 一行都不用改。
//
// ---- 抢占输入必须做三路，缺一不可 ----
//   1. 事件路径：本层 OnEvent 返回 true，分发循环 break，游戏层收不到；
//   2. 轮询路径：打开时 input.SetEnabled(false)，IsKeyDown/WasKeyPressed 全 false；
//   3. 字符路径：打开时 window.SetTextInputEnabled(true)。
//      SDL3 **默认不发** TEXT_INPUT 事件，漏了这一条的表现是"回车/Esc 都有反应，
//      打字母一个字都进不来"——而且它不报任何错（实机第一版就是栽在这里）。
// 只做 (1) 的话，靠轮询读输入的游戏层照样会动（SandboxLayer 每帧查 W）；
// 只做 (1)(2) 的话，控制台能开关但永远打不了字。
//
// 关闭有**两条**路径：F1 走 Toggle()，Esc 走 Console::HandleEvent 内部自关。
// 两条都必须收尾（恢复输入、关掉文本输入），否则键盘会永久停在屏蔽状态——
// 表现是"Esc 关掉控制台后按 P 暂停没反应"。
//
// ---- 按键 ----
//   F1            开关控制台（任何时候都响应，包括关着的时候）
//   Esc           关闭
//   Enter         执行（失败信息由 Console 打印）
//   Up/Down       翻历史
//   Tab           补全命令名
//   PageUp/Down   回溯输出；笔记本没有这俩键时用 Ctrl/Shift + ↑/↓
//   鼠标滚轮      也能回溯输出（笔记本上最顺手）
//   F2/F3         留给性能面板与调试绘制，本层不碰
//
// 关闭状态一律不拦截：包括 F2/F3 和鼠标。所以其它调试层可以和平共处。

#include <memory>
#include <string>
#include <string_view>

#include "app/Layer.h"
#include "assets/FontData.h"
#include "foundation/Console.h"
#include "foundation/ConsoleRenderer.h"

namespace gs {

class IRenderer2D;

class ConsoleLayer final : public Layer {
public:
    // 一次 PageUp/PageDown 翻几行。1 行太慢（320×240 只有 7 行可见），
    // 翻一屏又容易翻过头，3 行是折中。
    static constexpr int kScrollStep = 3;

    // 字体必须含中文：输出里的错误提示、"N 个匹配"都是中文，
    // 内置 pixel8 只有 ASCII，会把它们整段抹掉。默认用 16px Noto Sans SC。
    explicit ConsoleLayer(std::string_view fontPath = "fonts/gui/noto16.fnt");
    ~ConsoleLayer() override;

    ConsoleLayer(const ConsoleLayer&) = delete;
    ConsoleLayer& operator=(const ConsoleLayer&) = delete;

    void OnAttach(EngineContext& ctx) override;
    void OnDetach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;
    bool OnEvent(Event& event) override;

    [[nodiscard]] const char* GetName() const noexcept override { return "ConsoleLayer"; }

    // 游戏侧在这里注册命令：
    //     auto layer = std::make_unique<gs::ConsoleLayer>();
    //     layer->GetConsole().Register("quit", "quit   退出", [](gs::Console& c, auto&) { ... });
    //     app.PushOverlay(std::move(layer));
    // 注意这样拿到的是 Layer 对象内部的 Console——Push 之后对象所有权归
    // Application，但这张引用在 Run() 期间一直有效。
    [[nodiscard]] Console& GetConsole() noexcept { return m_Console; }

    [[nodiscard]] bool IsOpen() const noexcept { return m_Console.IsOpen(); }

    // 着色器/字体/渲染器任一失败时为 false（此时按 F1 也不会崩，只是没画面）。
    [[nodiscard]] bool IsReady() const noexcept;

private:
    void Toggle();
    void SyncInputCapture();
    // direction > 0 = 往回翻（看更旧的）。
    void ScrollBy(int direction);

    std::string m_FontPath;

    Console m_Console;
    ConsoleRenderer m_Renderer;

    FontData m_Font;
    // 字体图集的纹理归 EngineContext::resources 所有（全引擎唯一一份缓存）。
    // 本层只借显存指针，不持有宿主——所以这里没有 ResourceManager 成员，
    // OnDetach 里也**不许**调 Clear()，否则会把游戏层的纹理一起打瞎。
    std::unique_ptr<IRenderer2D> m_Renderer2D;

    // 光标闪烁相位用的累计时间。不用 Clock：暂停时 game 的时间会停，
    // 但控制台的光标该照常闪（它是"活着"的提示，不是游戏时间）。
    float m_Time = 0.0f;

    // 修饰键状态，自己跟踪而不是查 input.IsKeyDown：
    // 控制台打开时 input 被整体屏蔽，查询一律返回 false，查不到 Ctrl（见 .cpp 的说明）。
    bool m_CtrlHeld = false;
    bool m_ShiftHeld = false;

    // 最近一次同步出去的"是否抢占输入"。OnUpdate 拿它和 m_Console.IsOpen() 对账，
    // 防止有新的关闭路径绕过 SyncInputCapture 导致键盘永久失效。
    bool m_Captured = false;
};

} // namespace gs
