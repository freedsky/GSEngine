#include "platform/backend/SDLInput.h"

#include "core/Assert.h"

#include <cstddef>

namespace eva {

void SDLInput::NewFrame() {
    // 边沿只保持一帧 —— 这是整个输入系统最核心的契约。
    // 清得早（在任何事件到达之前）会让本帧的按键全部丢失；
    // 清得晚（比如在渲染之后）会让一次点击被两帧同时看到。
    m_Pressed.fill(false);
    m_Released.fill(false);

    m_MousePressed.fill(false);
    m_MouseReleased.fill(false);

    // 增量类状态也归零：它们是"本帧发生的事"，不是"当前状态"。
    m_MouseDelta = glm::vec2(0.0f);
    m_ScrollDelta = glm::vec2(0.0f);

    // clear() 不释放容量，下一帧继续复用这块内存，稳态零分配。
    m_Text.clear();

    // 注意这几个**不清**：
    //   m_Down / m_MouseDown 是持续状态，由按下/抬起事件改变；
    //   m_MousePos 是绝对坐标，跨帧保留（否则每帧 delta 都会等于整个屏幕）。
}

void SDLInput::SetEnabled(bool enabled) {
    if (m_Enabled == enabled) {
        return;
    }
    m_Enabled = enabled;

    if (enabled) {
        return; // 重新打开时状态本来就是干净的，不需要再清一遍
    }

    // 关闭的这一刻必须清干净，理由见 Input.h：
    // 打开控制台时正按着 W，若不清，关掉控制台后 W 会永远算"按住"。
    m_Down.fill(false);
    m_Pressed.fill(false);
    m_Released.fill(false);
    m_MouseDown.fill(false);
    m_MousePressed.fill(false);
    m_MouseReleased.fill(false);
    m_MouseDelta = glm::vec2(0.0f);
    m_ScrollDelta = glm::vec2(0.0f);
    m_Text.clear();
    // m_MousePos 保留：它是绝对坐标，不是"按了什么"，屏蔽期间重新打开鼠标
    // 不该产生一个"从左上角瞬移过来"的假增量。
}

void SDLInput::OnEvent(const Event& event) {
    if (!m_Enabled) {
        return; // 屏蔽期间不更新任何状态
    }

    switch (event.GetType()) {
        case EventType::KeyPressed: {
            const auto& keyEvent = static_cast<const KeyPressedEvent&>(event);
            const Key key = keyEvent.GetKey();

            // Unknown 不是错误：窗口会收到未映射的 scancode（F13、多媒体键、
            // 某些键盘的"计算器"键），ToKey 返回 Unknown 完全正常。
            // 必须在这里静默丢弃——Key::Unknown 的值是 0，能通过下面的越界检查，
            // 一旦记进 0 号槽，AnyKeyDown() 就会在没人真正按键时返回 true。
            if (key == Key::Unknown) {
                break;
            }

            if (!IsValidKey(key)) {
                // Release 下 EVA_ASSERT 会消失，所以 return 必须留在 if 里，
                // 不能只靠断言来防越界。
                EVA_ASSERT(false, "Key 取值越界");
                return;
            }
            const std::size_t index = static_cast<std::size_t>(key);

            m_Down[index] = true;

            // 系统连发的 repeat 事件不算"刚按下"，否则菜单会连跳。
            if (!keyEvent.IsRepeat()) {
                m_Pressed[index] = true;
            }
            break;
        }

        case EventType::KeyReleased: {
            const auto& keyEvent = static_cast<const KeyReleasedEvent&>(event);
            const Key key = keyEvent.GetKey();

            // 与按下同理：Unknown 静默丢弃，否则会写 0 号槽造成状态错乱。
            if (key == Key::Unknown) {
                break;
            }

            if (!IsValidKey(key)) {
                EVA_ASSERT(false, "Key 取值越界");
                return;
            }
            const std::size_t index = static_cast<std::size_t>(key);

            m_Down[index] = false;
            m_Released[index] = true;
            break;
        }

        case EventType::MouseMoved: {
            const auto& moveEvent = static_cast<const MouseMovedEvent&>(event);
            const glm::vec2 position{moveEvent.X(), moveEvent.Y()};

            // 第一次收到移动时只记录位置，不产生 delta。
            // 否则鼠标初始位于 (640,360) 会算出一个"瞬移半屏"的增量——
            // 3D 相机拿它转视角会直接甩到天上去。
            if (m_HasMousePos) {
                m_MouseDelta += position - m_MousePos;
            }
            m_MousePos = position;
            m_HasMousePos = true;
            break;
        }

        case EventType::MouseButtonPressed: {
            const auto& buttonEvent = static_cast<const MouseButtonPressedEvent&>(event);
            if (!IsValidButton(buttonEvent.GetButton())) {
                EVA_ASSERT(false, "MouseButton 取值越界");
                return;
            }
            const std::size_t index = static_cast<std::size_t>(buttonEvent.GetButton());

            m_MouseDown[index] = true;
            // 鼠标键不会像键盘那样连发 repeat，按下即边沿。
            m_MousePressed[index] = true;
            break;
        }

        case EventType::MouseButtonReleased: {
            const auto& buttonEvent = static_cast<const MouseButtonReleasedEvent&>(event);
            if (!IsValidButton(buttonEvent.GetButton())) {
                EVA_ASSERT(false, "MouseButton 取值越界");
                return;
            }
            const std::size_t index = static_cast<std::size_t>(buttonEvent.GetButton());

            m_MouseDown[index] = false;
            m_MouseReleased[index] = true;
            break;
        }

        case EventType::MouseScrolled: {
            const auto& scrollEvent = static_cast<const MouseScrolledEvent&>(event);
            // 累加而不是覆盖：一帧内可能到达多个滚轮事件（快速拨动），
            // 只留最后一个会把滚动速度削掉一大半。
            m_ScrollDelta += glm::vec2{scrollEvent.XOffset(), scrollEvent.YOffset()};
            break;
        }

        case EventType::TextInput: {
            const auto& textEvent = static_cast<const TextInputEvent&>(event);
            // 拼接：输入法整词提交时可能连发多个事件，也可能一个事件带多字。
            m_Text += textEvent.GetText();
            break;
        }

        default:
            // 窗口尺寸/焦点等事件与输入状态无关，由 Application 和 Layer 直接处理。
            break;
    }
}

bool SDLInput::IsKeyDown(Key key) const {
    return IsValidKey(key) && m_Down[static_cast<std::size_t>(key)];
}

bool SDLInput::WasKeyPressed(Key key) const {
    return IsValidKey(key) && m_Pressed[static_cast<std::size_t>(key)];
}

bool SDLInput::WasKeyReleased(Key key) const {
    return IsValidKey(key) && m_Released[static_cast<std::size_t>(key)];
}

bool SDLInput::AnyKeyDown() const {
    // 线性扫 256 个 bool ≈ 几十纳秒，每帧调用一两次可以忽略。
    // 若将来发现它在剖面里出现，再改成维护 m_DownCount 计数器。
    for (std::size_t i = 0; i < kKeySlots; ++i) {
        if (m_Down[i]) {
            return true;
        }
    }
    return false;
}

glm::vec2 SDLInput::MousePosition() const {
    return m_MousePos;
}

glm::vec2 SDLInput::MouseDelta() const {
    return m_MouseDelta;
}

bool SDLInput::IsMouseButtonDown(MouseButton button) const {
    return IsValidButton(button) && m_MouseDown[static_cast<std::size_t>(button)];
}

bool SDLInput::WasMouseButtonPressed(MouseButton button) const {
    return IsValidButton(button) && m_MousePressed[static_cast<std::size_t>(button)];
}

bool SDLInput::WasMouseButtonReleased(MouseButton button) const {
    return IsValidButton(button) && m_MouseReleased[static_cast<std::size_t>(button)];
}

glm::vec2 SDLInput::ScrollDelta() const {
    return m_ScrollDelta;
}

std::string_view SDLInput::TextThisFrame() const {
    return m_Text;
}

std::unique_ptr<IInput> CreateInput() {
    return std::make_unique<SDLInput>();
}

} // namespace eva
