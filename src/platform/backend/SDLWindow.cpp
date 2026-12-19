#include "platform/backend/SDLWindow.h"

#include "core/Log.h"

#include <SDL3/SDL.h>
// SDL3 的 Vulkan surface 创建/销毁函数；只在 .cpp 里出现，头文件不泄漏 SDL Vulkan 类型。
#include <SDL3/SDL_vulkan.h>

#include <memory>
#include <string>
#include <utility>

namespace gs {
namespace {

// SDL 的 scancode 是"物理键位"，和 Key 的语义一致。
// 这里用显式 switch 而不是算术推导：即使将来有人调整 Key 的声明顺序，
// 映射也不会悄悄错位。多写 60 行，换掉一类难查的 bug。
Key ToKey(SDL_Scancode scancode) noexcept {
    switch (scancode) {
        // 字母
        case SDL_SCANCODE_A: return Key::A;
        case SDL_SCANCODE_B: return Key::B;
        case SDL_SCANCODE_C: return Key::C;
        case SDL_SCANCODE_D: return Key::D;
        case SDL_SCANCODE_E: return Key::E;
        case SDL_SCANCODE_F: return Key::F;
        case SDL_SCANCODE_G: return Key::G;
        case SDL_SCANCODE_H: return Key::H;
        case SDL_SCANCODE_I: return Key::I;
        case SDL_SCANCODE_J: return Key::J;
        case SDL_SCANCODE_K: return Key::K;
        case SDL_SCANCODE_L: return Key::L;
        case SDL_SCANCODE_M: return Key::M;
        case SDL_SCANCODE_N: return Key::N;
        case SDL_SCANCODE_O: return Key::O;
        case SDL_SCANCODE_P: return Key::P;
        case SDL_SCANCODE_Q: return Key::Q;
        case SDL_SCANCODE_R: return Key::R;
        case SDL_SCANCODE_S: return Key::S;
        case SDL_SCANCODE_T: return Key::T;
        case SDL_SCANCODE_U: return Key::U;
        case SDL_SCANCODE_V: return Key::V;
        case SDL_SCANCODE_W: return Key::W;
        case SDL_SCANCODE_X: return Key::X;
        case SDL_SCANCODE_Y: return Key::Y;
        case SDL_SCANCODE_Z: return Key::Z;

        // 数字行
        case SDL_SCANCODE_0: return Key::Num0;
        case SDL_SCANCODE_1: return Key::Num1;
        case SDL_SCANCODE_2: return Key::Num2;
        case SDL_SCANCODE_3: return Key::Num3;
        case SDL_SCANCODE_4: return Key::Num4;
        case SDL_SCANCODE_5: return Key::Num5;
        case SDL_SCANCODE_6: return Key::Num6;
        case SDL_SCANCODE_7: return Key::Num7;
        case SDL_SCANCODE_8: return Key::Num8;
        case SDL_SCANCODE_9: return Key::Num9;

        // 功能键
        case SDL_SCANCODE_F1:  return Key::F1;
        case SDL_SCANCODE_F2:  return Key::F2;
        case SDL_SCANCODE_F3:  return Key::F3;
        case SDL_SCANCODE_F4:  return Key::F4;
        case SDL_SCANCODE_F5:  return Key::F5;
        case SDL_SCANCODE_F6:  return Key::F6;
        case SDL_SCANCODE_F7:  return Key::F7;
        case SDL_SCANCODE_F8:  return Key::F8;
        case SDL_SCANCODE_F9:  return Key::F9;
        case SDL_SCANCODE_F10: return Key::F10;
        case SDL_SCANCODE_F11: return Key::F11;
        case SDL_SCANCODE_F12: return Key::F12;

        // 方向与控制
        case SDL_SCANCODE_UP:        return Key::Up;
        case SDL_SCANCODE_DOWN:      return Key::Down;
        case SDL_SCANCODE_LEFT:      return Key::Left;
        case SDL_SCANCODE_RIGHT:     return Key::Right;
        case SDL_SCANCODE_SPACE:     return Key::Space;
        case SDL_SCANCODE_RETURN:    return Key::Enter;
        case SDL_SCANCODE_ESCAPE:    return Key::Escape;
        case SDL_SCANCODE_TAB:       return Key::Tab;
        case SDL_SCANCODE_BACKSPACE: return Key::Backspace;
        case SDL_SCANCODE_DELETE:    return Key::Delete;
        case SDL_SCANCODE_INSERT:    return Key::Insert;
        case SDL_SCANCODE_HOME:      return Key::Home;
        case SDL_SCANCODE_END:       return Key::End;
        case SDL_SCANCODE_PAGEUP:    return Key::PageUp;
        case SDL_SCANCODE_PAGEDOWN:  return Key::PageDown;

        // 修饰键
        case SDL_SCANCODE_LSHIFT: return Key::LeftShift;
        case SDL_SCANCODE_LCTRL:  return Key::LeftControl;
        case SDL_SCANCODE_LALT:   return Key::LeftAlt;
        case SDL_SCANCODE_RSHIFT: return Key::RightShift;
        case SDL_SCANCODE_RCTRL:  return Key::RightControl;
        case SDL_SCANCODE_RALT:   return Key::RightAlt;

        default: return Key::Unknown;
    }
}

// SDL 的按钮编号是 1..5，MouseButton 是 0..4。
// 同样用显式 switch：这个 -1 的偏移最容易在将来被"顺手优化"成算术转换，
// 一旦有人把 MouseButton::Left 改成 1，两边的 0/1 基准就会错开一位，
// 表现为"点左键没反应、点中键触发左键"——很难第一时间想到。
MouseButton ToMouseButton(Uint8 button) noexcept {
    switch (button) {
        case SDL_BUTTON_LEFT:   return MouseButton::Left;
        case SDL_BUTTON_MIDDLE: return MouseButton::Middle;
        case SDL_BUTTON_RIGHT:  return MouseButton::Right;
        case SDL_BUTTON_X1:     return MouseButton::X1;
        case SDL_BUTTON_X2:     return MouseButton::X2;
        default:                return MouseButton::Unknown;
    }
}

} // namespace

SDLWindow::SDLWindow(const WindowDesc& desc) : m_Api(desc.api), m_Vsync(desc.vsync) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        GS_LOG_ERROR("SDL 视频子系统初始化失败: {}", SDL_GetError());
        return;
    }

    if (desc.api == GraphicsApi::Vulkan) {
        // Vulkan 窗口：只要 SDL_WINDOW_VULKAN，不碰任何 SDL_GL_* 属性、不建 GL 上下文。
        // surface / swapchain 由 Vulkan 后端通过 CreateVulkanSurface 与 IWindow::Size 驱动。
        SDL_WindowFlags flags = SDL_WINDOW_VULKAN;
        if (desc.resizable) {
            flags |= SDL_WINDOW_RESIZABLE;
        }
        m_Window = SDL_CreateWindow(desc.title, desc.width, desc.height, flags);
        if (m_Window == nullptr) {
            GS_LOG_ERROR("Vulkan 窗口创建失败: {}", SDL_GetError());
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            return;
        }
    } else {
        // ---- OpenGL 路径：保持原有行为一字不改 ----
        //
        // 以下属性必须在创建窗口之前设置。
        // 3.3 Core 与 LearnOpenGL 教程、glad 的生成配置保持一致。
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

        // 2D 引擎不需要默认帧缓冲的深度/模板，省一点显存。
        // 注意：M2 的离屏 FBO 会自己创建需要的附件，与这里无关。
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);

        SDL_WindowFlags flags = SDL_WINDOW_OPENGL;
        if (desc.resizable) {
            flags |= SDL_WINDOW_RESIZABLE;
        }

        m_Window = SDL_CreateWindow(desc.title, desc.width, desc.height, flags);
        if (m_Window == nullptr) {
            GS_LOG_ERROR("窗口创建失败: {}", SDL_GetError());
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            return;
        }

        m_GLContext = SDL_GL_CreateContext(m_Window);
        if (m_GLContext == nullptr) {
            GS_LOG_ERROR("GL 上下文创建失败: {}", SDL_GetError());
            SDL_DestroyWindow(m_Window);
            m_Window = nullptr;
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            return;
        }

        if (!SDL_GL_MakeCurrent(m_Window, static_cast<SDL_GLContext>(m_GLContext))) {
            GS_LOG_WARN("SDL_GL_MakeCurrent 失败: {}", SDL_GetError());
        }

        if (!SDL_GL_SetSwapInterval(desc.vsync ? 1 : 0)) {
            GS_LOG_WARN("垂直同步设置失败: {}", SDL_GetError());
        }

        // 诊断用：确认 vsync 是否真的被接受，以及窗口所在显示器的刷新率。
        int swapInterval = -1;
        if (SDL_GL_GetSwapInterval(&swapInterval)) {
            GS_LOG_INFO("SwapInterval: requested={} actual={}",
                         desc.vsync ? 1 : 0, swapInterval);
        } else {
            GS_LOG_WARN("查询 SwapInterval 失败: {}", SDL_GetError());
        }
    }

    const SDL_DisplayID display = SDL_GetDisplayForWindow(m_Window);
    const SDL_DisplayMode* mode =
        display != 0 ? SDL_GetCurrentDisplayMode(display) : nullptr;
    if (mode != nullptr) {
        m_RefreshRate = mode->refresh_rate;
        GS_LOG_INFO("显示模式: {}x{} @ {:.2f}Hz", mode->w, mode->h, mode->refresh_rate);
    }

    const char* driver = SDL_GetCurrentVideoDriver();
    GS_LOG_INFO("窗口已创建: {}x{} \"{}\" (视频驱动: {})",
                 desc.width, desc.height, desc.title,
                 driver != nullptr ? driver : "unknown");
}

SDLWindow::~SDLWindow() {
    // 顺序不能反：GL 上下文依附于窗口，必须先销毁上下文，再销毁窗口。
    if (m_GLContext != nullptr) {
        SDL_GL_DestroyContext(static_cast<SDL_GLContext>(m_GLContext));
        m_GLContext = nullptr;
    }
    if (m_Window != nullptr) {
        SDL_DestroyWindow(m_Window);
        m_Window = nullptr;
    }
    // 与构造里的 InitSubSystem 配对；SDL 内部按引用计数处理，
    // 多个窗口各自初始化/退出也不会互相干扰。
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

void SDLWindow::PushEvent(std::unique_ptr<Event> event) {
    if (event != nullptr) {
        m_Pending.push_back(std::move(event));
    }
}

void SDLWindow::PollEvents() {
    if (m_Window == nullptr) {
        return;
    }

    SDL_Event sdlEvent;
    while (SDL_PollEvent(&sdlEvent)) {
        // 原始事件旁路：放在 switch 之前，保证监听者（如 ImGui 后端）看到全部原始事件，
        // 不按事件类型过滤——鼠标移动、滚轮、文本输入都需要原样转发。
        if (m_RawListener != nullptr) {
            m_RawListener(m_RawUser, &sdlEvent);
        }

        switch (sdlEvent.type) {
            case SDL_EVENT_QUIT:
                m_ShouldClose = true;
                break;

            case SDL_EVENT_WINDOW_RESIZED:
                PushEvent(std::make_unique<WindowResizeEvent>(sdlEvent.window.data1,
                                                              sdlEvent.window.data2));
                break;

            case SDL_EVENT_KEY_DOWN:
                // 用 scancode 而不是 keycode：scancode 是物理键位，与键盘布局无关。
                PushEvent(std::make_unique<KeyPressedEvent>(ToKey(sdlEvent.key.scancode),
                                                            sdlEvent.key.repeat));
                break;

            case SDL_EVENT_KEY_UP:
                PushEvent(std::make_unique<KeyReleasedEvent>(ToKey(sdlEvent.key.scancode)));
                break;

            // ---- 鼠标 ----
            // SDL3 的坐标已经是 float（SDL2 是 Sint32），不需要转换。
            case SDL_EVENT_MOUSE_MOTION:
                PushEvent(std::make_unique<MouseMovedEvent>(sdlEvent.motion.x,
                                                           sdlEvent.motion.y));
                break;

            case SDL_EVENT_MOUSE_BUTTON_DOWN: {
                const MouseButton button = ToMouseButton(sdlEvent.button.button);
                // 未知按钮（比如鼠标侧键的第 6、7 号）在这里就丢弃：
                // 上层没有任何人监听它们，发出去只会让 SDLInput 报越界断言。
                if (button != MouseButton::Unknown) {
                    PushEvent(std::make_unique<MouseButtonPressedEvent>(button));
                }
                break;
            }

            case SDL_EVENT_MOUSE_BUTTON_UP: {
                const MouseButton button = ToMouseButton(sdlEvent.button.button);
                if (button != MouseButton::Unknown) {
                    PushEvent(std::make_unique<MouseButtonReleasedEvent>(button));
                }
                break;
            }

            case SDL_EVENT_MOUSE_WHEEL:
                // 不处理 wheel.direction：用户开了"自然滚动"时 SDL 会把值翻好，
                // 我们尊重这个选择，不再二次翻转（那样会让滚动手感反掉）。
                PushEvent(std::make_unique<MouseScrolledEvent>(sdlEvent.wheel.x,
                                                               sdlEvent.wheel.y));
                break;

            // ---- 文本 ----
            // 与 KEY_DOWN 并存：按键负责游戏操作，文本负责输入框。
            // 注意文本事件是按"字符"来的，按住 A 只会产生一次（系统重复的是按键事件）。
            case SDL_EVENT_TEXT_INPUT:
                // SDL 保证以 '\0' 结尾、UTF-8 编码。
                if (sdlEvent.text.text[0] != '\0') {
                    PushEvent(std::make_unique<TextInputEvent>(
                        std::string(sdlEvent.text.text)));
                }
                break;

            // ---- 焦点 ----
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                PushEvent(std::make_unique<WindowFocusEvent>(true));
                break;

            case SDL_EVENT_WINDOW_FOCUS_LOST:
                PushEvent(std::make_unique<WindowFocusEvent>(false));
                break;

            default:
                // 键盘/鼠标之外的事件（游戏手柄、剪贴板、显示器变化）留给后续里程碑。
                break;
        }
    }
}

std::unique_ptr<Event> SDLWindow::PollEvent() {
    if (m_Pending.empty()) {
        return nullptr;
    }
    std::unique_ptr<Event> event = std::move(m_Pending.front());
    m_Pending.pop_front();
    return event;
}

void SDLWindow::SwapBuffers() {
    // Vulkan 窗口：呈现由 VKDevice::EndFrame 提交并 present，这里没有可做的事。
    if (m_Window != nullptr && m_Api == GraphicsApi::OpenGL) {
        SDL_GL_SwapWindow(m_Window);
    }
}

void SDLWindow::RequestClose() {
    m_ShouldClose = true;
}

bool SDLWindow::ShouldClose() const {
    return m_ShouldClose;
}

Extent2D SDLWindow::Size() const {
    Extent2D size{};
    if (m_Window != nullptr) {
        SDL_GetWindowSize(m_Window, &size.width, &size.height);
    }
    return size;
}

void SDLWindow::SetTextInputEnabled(bool enabled) {
    if (m_Window == nullptr) {
        return;
    }

    if (enabled) {
        // SDL3 的文档写明 "Text input events are not received by default"，
        // 不调这个函数就永远收不到 SDL_EVENT_TEXT_INPUT——比"收不到"更糟的是
        // 它不报任何错，表现为"打字没反应"，很容易被误判成事件翻译写错了。
        if (!SDL_StartTextInput(m_Window)) {
            GS_LOG_WARN("开启文本输入失败: {}", SDL_GetError());
        } else {
            GS_LOG_INFO("文本输入已开启（输入法激活时会吞按键，属平台行为）");
        }
    } else {
        SDL_StopTextInput(m_Window);
    }
}

void* SDLWindow::GetProcAddress(const char* name) {
    // 仅 OpenGL 窗口有 GL 上下文；Vulkan 后端不使用这条路径（volk 直接加载 vulkan-1.dll）。
    if (m_Api != GraphicsApi::OpenGL) {
        return nullptr;
    }
    // SDL_FunctionPointer 是函数指针；转成 void* 是给 glad 的加载器用的。
    return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name));
}

bool SDLWindow::CreateVulkanSurface(void* instance, void** outSurface) {
    if (m_Window == nullptr || instance == nullptr || outSurface == nullptr) {
        return false;
    }
    if (m_Api != GraphicsApi::Vulkan) {
        GS_LOG_ERROR("CreateVulkanSurface: 当前窗口不是以 Vulkan 方式创建的（{}）",
                     ToString(m_Api));
        return false;
    }

    // SDL 头文件把 VkInstance / VkSurfaceKHR 定义成不透明指针（x64 上），
    // 这里只做 void* 与句柄类型之间的搬运，不调用任何 Vulkan 函数。
    VkSurfaceKHR surface = nullptr;
    if (!SDL_Vulkan_CreateSurface(m_Window, reinterpret_cast<VkInstance>(instance),
                                  nullptr, &surface)) {
        GS_LOG_ERROR("SDL_Vulkan_CreateSurface 失败: {}", SDL_GetError());
        return false;
    }

    *outSurface = reinterpret_cast<void*>(surface);
    return true;
}

void SDLWindow::DestroyVulkanSurface(void* instance, void* surface) {
    if (instance == nullptr || surface == nullptr) {
        return;
    }
    SDL_Vulkan_DestroySurface(reinterpret_cast<VkInstance>(instance),
                              reinterpret_cast<VkSurfaceKHR>(surface), nullptr);
}

void* SDLWindow::NativeHandle() const {
    return m_Window;
}

void* SDLWindow::GLContextHandle() const noexcept {
    // OpenGL 窗口为 SDL_GLContext 句柄；Vulkan 窗口不创建 GL 上下文，保持 nullptr。
    return m_GLContext;
}

void SDLWindow::SetRawEventListener(RawEventListener listener, void* user) {
    m_RawListener = listener;
    m_RawUser = user;
}

std::unique_ptr<IWindow> CreateWindow(const WindowDesc& desc) {
    auto window = std::make_unique<SDLWindow>(desc);
    if (!window->IsValid()) {
        return nullptr;
    }
    return window;
}

} // namespace gs
