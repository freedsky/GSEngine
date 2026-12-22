#pragma once

// 本文件是全引擎依赖最少的通信层：所有后续模块（platform/Input、app/Layer、
// app/Application）都通过它通信，因此它必须待在依赖图的最底部。
//
// M0 时它"不 include 任何东西"。M3 打破了这一点——TextInputEvent 需要持有
// UTF-8 文本（std::string），因为一次输入法提交可能是多个字符。
// 为什么不用 string_view：SDL 的 event.text.text 是栈上的临时缓冲，
// 事件要活到下一帧的分发阶段，只存视图会悬空。
// 代价只有 <string>（相对 <vector>/<filesystem> 很轻），可以接受。
#include <string>
#include <utility>

#include <glm/glm.hpp>

#include "core/SlotMap.h"

// ---------------------------------------------------------------------------
// Key：物理键位枚举
// ---------------------------------------------------------------------------
// 为什么放在 core/Event.h 而不是 platform/Input.h？
//   KeyPressedEvent 需要携带按键，而 core 层不允许向上依赖 platform 层
//   （依赖方向：platform -> core）。所以 Key 必须住在 core 里，
//   M0.2 的 platform/Input.h 直接复用这个枚举。
//
// 语义是"物理键位"（键盘上印着什么），不是"字符"。
// 好处：俄文/法文键盘上按印着 W 的键，得到的仍是 Key::W，WASD 不会跑位。
// 字符输入（含输入法）走 TextInput 事件，两者互不混淆。

namespace gs {
    enum class Key {
        Unknown = 0,

        // 字母行
        A, B, C, D, E, F, G, H, I, J, K, L, M,
        N, O, P, Q, R, S, T, U, V, W, X, Y, Z,

        // 数字行
        Num0, Num1, Num2, Num3, Num4, Num5,
        Num6, Num7, Num8, Num9,

        // 功能键
        F1, F2, F3, F4, F5, F6,
        F7, F8, F9, F10, F11, F12,

        // 方向键与控制键
        Up, Down, Left, Right,
        Space, Enter, Escape, Tab,
        Backspace, Delete, Insert,
        Home, End, PageUp, PageDown,

        // 修饰键（区分左右，手柄映射时有用）
        LeftShift, LeftControl, LeftAlt,
        RightShift, RightControl, RightAlt,
    };

    // ---------------------------------------------------------------------------
    // MouseButton：鼠标键
    // ---------------------------------------------------------------------------
    // 和 Key 分开放，不混进同一个枚举。理由：
    //   - 键盘的 "Left" 是方向键，鼠标的 "Left" 是左键——同名不同义，混在一起是灾难；
    //   - 手柄的 A/B/X/Y 将来也要有自己的枚举，三套语义不该共用一个类型。
    //
    // 数值与 SDL 保持独立：SDL 的 Left 是 1，这里是 0。
    // 具体的数值不重要，重要的是转换只在 SDLWindow.cpp 一处发生。
    enum class MouseButton {
        Unknown = -1,
        Left = 0,
        Middle,
        Right,
        X1,
        X2,
    };

    // MouseButton 有多少个有效值（不含 Unknown）。SDLInput 用它定数组大小。
    inline constexpr int kMouseButtonCount = 5;

    // ---------------------------------------------------------------------------
    // EventType 与 Event 基类
    // ---------------------------------------------------------------------------

    enum class EventType : int {
        None = 0,

        // 窗口类（M0 就有）
        WindowClose,
        WindowResize,
        // 窗口焦点：失焦时游戏通常该自动暂停（Pong 的暂停逻辑会用到）
        WindowFocus,

        // 键盘类（M0 就有）
        KeyPressed,
        KeyReleased,

        // 鼠标与文本类（M3.1 补齐，枚举值早于实现两轮就占好了位）
        MouseMoved,
        MouseButtonPressed,
        MouseButtonReleased,
        MouseScrolled,
        TextInput,

        // 物理碰撞类（M9.1 起；2D/3D 对称，trigger 由 isTrigger 标志区分）
        CollisionEnter2D,
        CollisionExit2D,
        CollisionEnter3D,
        CollisionExit3D,
    };

    // 事件基类。设计核心是 m_Handled 标志：
    // 分发循环"倒序遍历 Layer，谁处理了谁拦截"——标志位让"拦截"成为可查询的状态，
    // 而不是靠层层返回值传递。
    class Event {
    public:
        virtual ~Event() = default;

        // 运行时取类型：事件对象在队列里以基类指针存在，必须虚函数才能识别。
        [[nodiscard]] virtual EventType GetType() const noexcept = 0;

        [[nodiscard]] bool IsHandled() const noexcept { return m_Handled; }
        void MarkHandled() noexcept { m_Handled = true; }

    private:
        bool m_Handled = false;
    };

    // ---------------------------------------------------------------------------
    // 具体事件（M0 范围：窗口 + 键盘）
    // ---------------------------------------------------------------------------
    // 每个类提供两套类型标识：
    //   GetStaticType()  —— 静态函数，编译期已知，给 EventDispatcher 做比对
    //   GetType()        —— 虚函数，运行时经基类指针调用
    // 两者返回同一个值，Dispatcher 靠前者省掉一次虚调用。

    class WindowCloseEvent final : public Event {
    public:
        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::WindowClose; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }
    };

    class WindowResizeEvent final : public Event {
    public:
        WindowResizeEvent(int width, int height) noexcept
            : m_Width(width), m_Height(height) {
        }

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::WindowResize; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        // 逻辑像素（乘 DPI 缩放前的值），整数放大计算会用它
        [[nodiscard]] int Width() const noexcept { return m_Width; }
        [[nodiscard]] int Height() const noexcept { return m_Height; }

    private:
        int m_Width = 0;
        int m_Height = 0;
    };

    // 窗口焦点变化。M3.5 的 DebugOverlay 和 Pong 的"失焦自动暂停"都用它。
    // 为什么是事件而不是 Input 的查询：焦点是**状态变化**，不是持续状态；
    // 用查询的话你得每帧比较上一次的值，等于把边沿检测推给每个使用者。
    class WindowFocusEvent final : public Event {
    public:
        explicit WindowFocusEvent(bool focused) noexcept : m_Focused(focused) {}

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::WindowFocus; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] bool IsFocused() const noexcept { return m_Focused; }

    private:
        bool m_Focused = false;
    };

    class KeyPressedEvent final : public Event {
    public:
        explicit KeyPressedEvent(Key key, bool repeat = false) noexcept
            : m_Key(key), m_Repeat(repeat) {
        }

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::KeyPressed; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] Key GetKey() const noexcept { return m_Key; }
        // 按住不放时操作系统会连续发 repeat=true 的事件。
        // 菜单/对话只响应 repeat=false，否则"按一次跳十格"。
        [[nodiscard]] bool IsRepeat() const noexcept { return m_Repeat; }

    private:
        Key m_Key = Key::Unknown;
        bool m_Repeat = false;
    };

    class KeyReleasedEvent final : public Event {
    public:
        explicit KeyReleasedEvent(Key key) noexcept : m_Key(key) {}

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::KeyReleased; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] Key GetKey() const noexcept { return m_Key; }

    private:
        Key m_Key = Key::Unknown;
    };

    // ---------------------------------------------------------------------------
    // 鼠标与文本（M3.1）
    // ---------------------------------------------------------------------------

    // 鼠标移动。坐标是**窗口逻辑像素**，原点左上、y 向下，与引擎全局约定一致。
    //
    // 注意：开了虚拟分辨率（M2.5）时，这个坐标是 1280×720 的窗口坐标，
    // **不能**直接喂给 Camera2D::ScreenToWorld——后者期望的是 320×240 的
    // 渲染目标坐标。中间要减 letterbox 偏移、除以缩放倍数。
    // 这个逆变换属于 Presenter 的职责，M6 做鼠标拾取时再补，别在这里猜。
    class MouseMovedEvent final : public Event {
    public:
        MouseMovedEvent(float x, float y) noexcept : m_X(x), m_Y(y) {}

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::MouseMoved; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] float X() const noexcept { return m_X; }
        [[nodiscard]] float Y() const noexcept { return m_Y; }

    private:
        float m_X = 0.0f;
        float m_Y = 0.0f;
    };

    class MouseButtonPressedEvent final : public Event {
    public:
        explicit MouseButtonPressedEvent(MouseButton button) noexcept : m_Button(button) {}

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::MouseButtonPressed; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] MouseButton GetButton() const noexcept { return m_Button; }

    private:
        MouseButton m_Button = MouseButton::Unknown;
    };

    class MouseButtonReleasedEvent final : public Event {
    public:
        explicit MouseButtonReleasedEvent(MouseButton button) noexcept : m_Button(button) {}

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::MouseButtonReleased; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] MouseButton GetButton() const noexcept { return m_Button; }

    private:
        MouseButton m_Button = MouseButton::Unknown;
    };

    // 滚轮。约定：yOffset > 0 表示"向上滚/远离用户"（SDL 原生方向，不翻转）。
    // 为什么强调这一点：Windows 的 WM_MOUSEWHEEL、浏览器的 wheel、SDL 三者的
    // 符号约定历史上并不统一；写在这里，将来换后端时不会静默反掉。
    class MouseScrolledEvent final : public Event {
    public:
        MouseScrolledEvent(float xOffset, float yOffset) noexcept
            : m_XOffset(xOffset), m_YOffset(yOffset) {
        }

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::MouseScrolled; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] float XOffset() const noexcept { return m_XOffset; }
        [[nodiscard]] float YOffset() const noexcept { return m_YOffset; }

    private:
        float m_XOffset = 0.0f;
        float m_YOffset = 0.0f;
    };

    // 文本输入（UTF-8）。
    //
    // 与 KeyPressedEvent 的分工：
    //   Key 是物理键位——"按了印着 A 的键"，不管输入法在干什么；
    //   Text 是最终字符——中文输入法会把一串按键组合成一个"你"。
    // 游戏里区分二者：移动/射击用 Key，输入名字/聊天用 Text。
    //
    // 一次事件可能带多个字符（输入法整词提交、粘贴），所以是 string 不是 char。
    class TextInputEvent final : public Event {
    public:
        // 不是 noexcept：按值传参时构造临时 string 可能抛 bad_alloc。
        explicit TextInputEvent(std::string text) : m_Text(std::move(text)) {}

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::TextInput; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] const std::string& GetText() const noexcept { return m_Text; }

    private:
        std::string m_Text;
    };

    // ---------------------------------------------------------------------------
    // 物理碰撞事件（M9.1）
    // ---------------------------------------------------------------------------
    // 实体以世代句柄 Handle 承载（framework 的 EntityId 与 Handle 同类型）。
    // 法线约定：世界空间单位向量，由 bodyA 指向 bodyB；位置/冲量仅 Begin 非 trigger 有效。
    // 事件由 Scene 的物理事件队列产出，宿主每帧取出后转发给 Layer::OnEvent。

    class CollisionEnter2DEvent final : public Event {
    public:
        CollisionEnter2DEvent(Handle a, Handle b, const glm::vec2& point,
                              const glm::vec2& normal, float impulse, bool isTrigger,
                              float depth = 0.0f) noexcept
            : m_A(a), m_B(b), m_Point(point), m_Normal(normal), m_Impulse(impulse),
              m_IsTrigger(isTrigger), m_Depth(depth) {
        }

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::CollisionEnter2D; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] Handle A() const noexcept { return m_A; }
        [[nodiscard]] Handle B() const noexcept { return m_B; }
        [[nodiscard]] const glm::vec2& Point() const noexcept { return m_Point; }
        [[nodiscard]] const glm::vec2& Normal() const noexcept { return m_Normal; }
        [[nodiscard]] float Impulse() const noexcept { return m_Impulse; }
        [[nodiscard]] float Depth() const noexcept { return m_Depth; }
        [[nodiscard]] bool IsTrigger() const noexcept { return m_IsTrigger; }

    private:
        Handle m_A{};
        Handle m_B{};
        glm::vec2 m_Point{0.0f, 0.0f};
        glm::vec2 m_Normal{0.0f, 0.0f};
        float m_Impulse = 0.0f;
        bool m_IsTrigger = false;
        float m_Depth = 0.0f;
    };

    class CollisionExit2DEvent final : public Event {
    public:
        CollisionExit2DEvent(Handle a, Handle b, bool isTrigger) noexcept
            : m_A(a), m_B(b), m_IsTrigger(isTrigger) {
        }

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::CollisionExit2D; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] Handle A() const noexcept { return m_A; }
        [[nodiscard]] Handle B() const noexcept { return m_B; }
        [[nodiscard]] bool IsTrigger() const noexcept { return m_IsTrigger; }

    private:
        Handle m_A{};
        Handle m_B{};
        bool m_IsTrigger = false;
    };

    class CollisionEnter3DEvent final : public Event {
    public:
        CollisionEnter3DEvent(Handle a, Handle b, const glm::vec3& point,
                              const glm::vec3& normal, float impulse, bool isTrigger) noexcept
            : m_A(a), m_B(b), m_Point(point), m_Normal(normal), m_Impulse(impulse),
              m_IsTrigger(isTrigger) {
        }

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::CollisionEnter3D; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] Handle A() const noexcept { return m_A; }
        [[nodiscard]] Handle B() const noexcept { return m_B; }
        [[nodiscard]] const glm::vec3& Point() const noexcept { return m_Point; }
        [[nodiscard]] const glm::vec3& Normal() const noexcept { return m_Normal; }
        [[nodiscard]] float Impulse() const noexcept { return m_Impulse; }
        [[nodiscard]] bool IsTrigger() const noexcept { return m_IsTrigger; }

    private:
        Handle m_A{};
        Handle m_B{};
        glm::vec3 m_Point{0.0f, 0.0f, 0.0f};
        glm::vec3 m_Normal{0.0f, 0.0f, 0.0f};
        float m_Impulse = 0.0f;
        bool m_IsTrigger = false;
    };

    class CollisionExit3DEvent final : public Event {
    public:
        CollisionExit3DEvent(Handle a, Handle b, bool isTrigger) noexcept
            : m_A(a), m_B(b), m_IsTrigger(isTrigger) {
        }

        [[nodiscard]] static constexpr EventType GetStaticType() noexcept { return EventType::CollisionExit3D; }
        [[nodiscard]] EventType GetType() const noexcept override { return GetStaticType(); }

        [[nodiscard]] Handle A() const noexcept { return m_A; }
        [[nodiscard]] Handle B() const noexcept { return m_B; }
        [[nodiscard]] bool IsTrigger() const noexcept { return m_IsTrigger; }

    private:
        Handle m_A{};
        Handle m_B{};
        bool m_IsTrigger = false;
    };

    // ---------------------------------------------------------------------------
    // EventDispatcher：把"类型判断 + 转型 + 调用回调"三步收拢成一个模板
    // ---------------------------------------------------------------------------

    class EventDispatcher {
    public:
        explicit EventDispatcher(Event& event) noexcept : m_Event(event) {}

        // 用法：
        //   EventDispatcher dispatcher(e);
        //   if (dispatcher.Dispatch<KeyPressedEvent>([](const KeyPressedEvent& k) {
        //           return k.GetKey() == Key::Escape; })) { ... }
        //
        // 返回值语义：
        //   false —— 事件类型不匹配，没有调用 handler
        //   true  —— 类型匹配且已调用 handler；handler 的返回值写入了 Handled 标志
        template <typename T, typename Handler>
        bool Dispatch(const Handler& handler) {
            if (m_Event.GetType() != T::GetStaticType()) {
                return false;
            }
            // 类型已核对，这里的安全转型是成立的。
            // handler 返回 true 才标记 Handled；返回 false 表示"这层不处理"，
            // 标志保持未设置，下层还有机会。
            const bool handled = handler(static_cast<T&>(m_Event));
            if (handled) {
                m_Event.MarkHandled();
            }
            return true;
        }

    private:
        Event& m_Event;
    };
}


