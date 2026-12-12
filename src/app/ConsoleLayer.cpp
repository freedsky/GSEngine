#include "app/ConsoleLayer.h"

#include "app/EngineContext.h"
#include "assets/AssetPaths.h"
#include "assets/loaders/BmFontLoader.h"
#include "core/Event.h"
#include "core/Log.h"
#include "foundation/ResourceManager.h"
#include "platform/FileSystem.h"
#include "platform/Input.h"
#include "platform/Window.h"
#include "render/Renderer2D.h"
#include "render/Shader.h"
#include "render/Texture.h"

namespace eva {

ConsoleLayer::ConsoleLayer(std::string_view fontPath) : m_FontPath(fontPath) {}

ConsoleLayer::~ConsoleLayer() = default;

bool ConsoleLayer::IsReady() const noexcept {
    return m_Renderer2D != nullptr && m_Renderer.IsReady();
}

void ConsoleLayer::OnAttach(EngineContext& ctx) {
    Layer::OnAttach(ctx);

    // 着色器源码由调用方读（render 层不读文件，见 docs/CONVENTIONS.md）。
    const auto vertexSource = FileSystem::ReadText(AssetPaths::PathOf("shaders/sprite.vert"));
    const auto fragmentSource = FileSystem::ReadText(AssetPaths::PathOf("shaders/sprite.frag"));
    if (!vertexSource || !fragmentSource) {
        EVA_LOG_ERROR("ConsoleLayer: 读取着色器源码失败，控制台不会显示");
        return;
    }

    ShaderSource source;
    source.name = "sprite";
    source.vertex = *vertexSource;
    source.fragment = *fragmentSource;

    m_Renderer2D = CreateRenderer2D(source);
    if (!m_Renderer2D) {
        EVA_LOG_ERROR("ConsoleLayer: Renderer2D 创建失败，控制台不会显示");
        return;
    }

    const auto font = BmFontLoader::LoadFromFile(m_FontPath);
    if (!font) {
        EVA_LOG_ERROR("ConsoleLayer: 字体加载失败 {}（控制台需要含中文的字体）", m_FontPath);
        return;
    }
    m_Font = *font;

    const ITexture* atlas = m_Ctx->resources.LoadTexture(m_Font.PagePath());
    if (!m_Renderer.Init(m_Font, atlas)) {
        EVA_LOG_ERROR("ConsoleLayer: 字体绑定失败 {}", m_Font.PagePath());
        return;
    }

    EVA_LOG_INFO("ConsoleLayer: 就绪 | F1 打开控制台 | 滚动：PageUp/PageDown、Ctrl/Shift+↑↓、鼠标滚轮");
}

void ConsoleLayer::OnDetach() {
    // 关着才能保证 input 的屏蔽被解除：不然退出时输入会一直停在"屏蔽"状态，
    // 下一个层（如果本层被换掉）就收不到任何输入了。
    if (m_Console.IsOpen()) {
        m_Console.SetOpen(false);
        SyncInputCapture();
    }

    // 只解绑渲染器。字体图集归 EngineContext::resources 所有，**这里不能 Clear**：
    // 清了会把游戏层仍在用的纹理一起释放（那些指针随即悬空）。
    // 清空的唯一时机是 Application 关机，且在所有 Layer Detach 之后。
    m_Renderer2D.reset();

    Layer::OnDetach();
}

void ConsoleLayer::OnUpdate(float dt) {
    m_Time += dt;

    // 不变量：屏蔽状态必须与开关状态一致。
    // Toggle() 和 Esc 两条路径都已经显式同步过，这里是兜底——
    // 将来若再加一条关闭路径（比如某条命令自己关掉控制台），
    // 漏掉同步也不会让键盘永久失效。比较一个 bool，代价可以忽略。
    if (m_Captured != m_Console.IsOpen()) {
        SyncInputCapture();
    }
}

void ConsoleLayer::OnRender() {
    if (m_Ctx == nullptr || !m_Console.IsOpen() || !IsReady()) {
        return;
    }

    // 不清屏：这是 overlay，清屏会把游戏层这一帧画的东西全擦掉。
    // （"清屏是 Layer 自己的职责"这条只对占满屏幕的普通层成立。）
    m_Renderer.Draw(*m_Renderer2D, m_Console, m_Ctx->renderSize, m_Time);
}

bool ConsoleLayer::OnEvent(Event& event) {
    const EventType type = event.GetType();

    // 修饰键自己跟踪，不从 input 查：控制台打开时 input 被整体屏蔽，
    // IsKeyDown 一律 false（那正是我们刚做的事），查不到 Ctrl。
    // 跟踪放在所有提前返回**之前**，关着的时候也要跟上状态。
    if (type == EventType::KeyPressed || type == EventType::KeyReleased) {
        const Key key = (type == EventType::KeyPressed)
                            ? static_cast<const KeyPressedEvent&>(event).GetKey()
                            : static_cast<const KeyReleasedEvent&>(event).GetKey();
        if (key == Key::LeftControl || key == Key::RightControl) {
            m_CtrlHeld = (type == EventType::KeyPressed);
        }
        if (key == Key::LeftShift || key == Key::RightShift) {
            m_ShiftHeld = (type == EventType::KeyPressed);
        }
    }

    // 窗口级事件永远放行：控制台开着也得能关窗口、切焦点
    // （失焦自动暂停依赖 WindowFocus 能到达游戏层）。
    switch (type) {
        case EventType::WindowClose:
        case EventType::WindowResize:
            return false;
        case EventType::WindowFocus:
            // 失焦时按着的修饰键再也收不到抬起事件，必须自己清掉，
            // 否则回来后 ↑ 会一直被当成 Ctrl+↑。
            m_CtrlHeld = false;
            m_ShiftHeld = false;
            return false;
        default:
            break;
    }

    // F1 任何时候都响应：控制台关闭时按 F1 要能打开。
    if (type == EventType::KeyPressed) {
        const auto& key = static_cast<const KeyPressedEvent&>(event);
        if (key.GetKey() == Key::F1 && !key.IsRepeat()) {
            Toggle();
            return true;
        }
    }

    if (!m_Console.IsOpen()) {
        return false; // 关着的时候不拦截任何东西（F2/F3、鼠标都留给游戏层）
    }

    // ---- 滚动 ----
    // PageUp/PageDown 归渲染层管：Console 只认识"输入行"，不认识"看到哪一行"。
    //
    // 笔记本键盘常常没有独立 PageUp/PageDown（要 Fn+方向键），所以补两条等价路径：
    //   Ctrl 或 Shift + ↑/↓   —— 不带修饰键的 ↑/↓ 仍然是翻历史
    //   鼠标滚轮              —— 笔记本上最顺手的一条
    if (type == EventType::KeyPressed) {
        const auto& key = static_cast<const KeyPressedEvent&>(event);
        const bool modified = m_CtrlHeld || m_ShiftHeld;
        switch (key.GetKey()) {
            case Key::PageUp:
                ScrollBy(+1);
                return true;
            case Key::PageDown:
                ScrollBy(-1);
                return true;
            case Key::Up:
                if (modified) {
                    ScrollBy(+1);
                    return true;
                }
                break;
            case Key::Down:
                if (modified) {
                    ScrollBy(-1);
                    return true;
                }
                break;
            default:
                break;
        }
    }
    if (type == EventType::MouseScrolled) {
        // y > 0 = 向上滚 = 看更旧的输出（与 SDL 原生方向一致）
        const float offset = static_cast<const MouseScrolledEvent&>(event).YOffset();
        if (offset > 0.0f) {
            ScrollBy(+1);
        } else if (offset < 0.0f) {
            ScrollBy(-1);
        }
        return true;
    }

    m_Console.HandleEvent(event);

    // Esc 是**另一条关闭路径**：Console::HandleEvent 自己把 m_Open 置了 false，
    // 不经过 Toggle()。这里必须补收尾，否则 input 永远停在屏蔽状态——
    // 表现就是"关掉控制台后按 P / W 全没反应"（实机踩到过）。
    if (!m_Console.IsOpen()) {
        m_Renderer.ScrollToBottom();
        SyncInputCapture();
        EVA_LOG_INFO("控制台已关闭（Esc）");
        return true;
    }

    // 回车提交后回到最新输出：否则刚执行完的命令结果可能被滚在上面看不见。
    if (type == EventType::KeyPressed &&
        static_cast<const KeyPressedEvent&>(event).GetKey() == Key::Enter) {
        m_Renderer.ScrollToBottom();
    }

    // 打开状态下吞掉一切：游戏层不该在控制台里打字的时候还在跑。
    return true;
}

void ConsoleLayer::ScrollBy(int direction) {
    // 上限要立刻夹住，所以把总行数一并传下去（理由见 ConsoleRenderer::ScrollLines）。
    m_Renderer.ScrollLines(direction * kScrollStep, m_Console.OutputLines().size());
}

void ConsoleLayer::Toggle() {
    m_Console.Toggle();
    if (!m_Console.IsOpen()) {
        m_Renderer.ScrollToBottom(); // 下次打开从最新输出看起
    }
    SyncInputCapture();
    EVA_LOG_INFO("控制台{}（F1 切换）", m_Console.IsOpen() ? "已打开" : "已关闭");
}

void ConsoleLayer::SyncInputCapture() {
    if (m_Ctx == nullptr) {
        return;
    }
    const bool open = m_Console.IsOpen();

    // 轮询路径：让 IsKeyDown / WasKeyPressed 一律返回 false（见头注释）。
    m_Ctx->input.SetEnabled(!open);

    // 字符路径：SDL3 **默认不发送** TEXT_INPUT 事件，必须显式开启，
    // 而且它不报错——漏了这一行就表现为"按键有反应、打字一个字都进不来"。
    // 一开一关而不是常开：常开时输入法会被激活，某些平台会吞掉 WASD 这类按键。
    m_Ctx->window.SetTextInputEnabled(open);

    m_Captured = open; // 留给 OnUpdate 做不变量检查

    // 每次开关都留一行"到底把输入恢复成什么样了"。
    // 这类 bug（关掉控制台后按键失灵）最难受的地方是：日志里只有"控制台已关闭"，
    // 看不出输入有没有跟着恢复。有这一行，"关掉了但输入还是屏蔽的"立刻现形。
    EVA_LOG_INFO("输入抢占: {} | 游戏输入 {} | 文本输入 {}", open ? "开" : "关",
                 open ? "屏蔽" : "恢复", open ? "开启" : "关闭");
}

} // namespace eva
