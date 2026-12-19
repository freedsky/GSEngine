#pragma once

#include <deque>
#include <memory>

#include "platform/Window.h"

// 前向声明 SDL 的类型，避免在头文件里 include <SDL3/SDL.h>。
// 只要成员里只出现指针，编译器不需要知道结构体的大小。
struct SDL_Window;

namespace gs {

// IWindow 的 SDL3 实现。
// 这是全仓库仅有的两个允许 include <SDL3/SDL.h> 的文件之一（另一个是同目录的 .cpp）。
class SDLWindow final : public IWindow {
public:
    explicit SDLWindow(const WindowDesc& desc);
    ~SDLWindow() override;

    // 构造失败（SDL 初始化失败、窗口创建失败）时不会抛异常，
    // 而是让 m_Window 保持 nullptr。工厂用这个函数判断是否要返回空指针。
    [[nodiscard]] bool IsValid() const noexcept { return m_Window != nullptr; }

    SDLWindow(const SDLWindow&) = delete;
    SDLWindow& operator=(const SDLWindow&) = delete;

    // ---- IWindow ----
    void PollEvents() override;
    [[nodiscard]] std::unique_ptr<Event> PollEvent() override;

    void SwapBuffers() override;

    void RequestClose() override;
    [[nodiscard]] bool ShouldClose() const override;

    [[nodiscard]] Extent2D Size() const override;

    [[nodiscard]] float DisplayRefreshRate() const override { return m_RefreshRate; }

    void SetTextInputEnabled(bool enabled) override;

    [[nodiscard]] GraphicsApi Api() const noexcept override { return m_Api; }
    [[nodiscard]] bool VsyncEnabled() const noexcept override { return m_Vsync; }
    void* GetProcAddress(const char* name) override;
    bool CreateVulkanSurface(void* instance, void** outSurface) override;
    void DestroyVulkanSurface(void* instance, void* surface) override;
    [[nodiscard]] void* NativeHandle() const override;
    [[nodiscard]] void* GLContextHandle() const noexcept override;
    void SetRawEventListener(RawEventListener listener, void* user) override;

private:
    void PushEvent(std::unique_ptr<Event> event);

    SDL_Window* m_Window = nullptr;

    // 创建窗口时按 WindowDesc.api 定下，之后不变。
    GraphicsApi m_Api = GraphicsApi::OpenGL;

    // 创建窗口时请求的垂直同步（WindowDesc.vsync）。供图形后端选呈现模式。
    bool m_Vsync = true;

    // 存 void* 而不是 SDL_GLContext：避免头文件依赖 SDL 的类型定义。
    // .cpp 里会转回 SDL_GLContext 使用，那里是完整类型。
    // Vulkan 窗口为 nullptr（不创建 GL 上下文）。
    void* m_GLContext = nullptr;

    bool m_ShouldClose = false;

    // 创建时读一次就存下来。每帧去问 SDL 没必要，而显示器热插拔换刷新率
    // 又要重新配限帧——那是比"帧率略不准"更麻烦的事，先不做。
    float m_RefreshRate = 0.0f;

    // 原始事件旁路监听者（未设置时 PollEvents 只多一次判空）。user 原样回传。
    RawEventListener m_RawListener = nullptr;
    void* m_RawUser = nullptr;

    // 用 deque 而不是 vector：每帧都要从队头取事件，
    // vector 的 pop_front 是 O(n)，deque 是 O(1)。
    std::deque<std::unique_ptr<Event>> m_Pending;
};

} // namespace gs
