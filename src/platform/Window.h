#pragma once

#include <memory>

#include "core/Event.h"
#include "core/Types.h"
#include "render/GraphicsApi.h"

namespace gs {

// 创建窗口时的配置。聚合体，用 designated initializers 写起来最清楚：
//   WindowDesc desc{ .width = 1280, .height = 720, .title = "GSEngine" };
struct WindowDesc {
    int width = 1280;
    int height = 720;

    // 只保存指针，SDL 会在创建窗口时拷贝标题。
    // 所以传字面量或生命周期足够长的字符串，不要传临时 std::string。
    const char* title = "GSEngine";

    bool vsync = true;
    bool resizable = true;

    // 窗口要配合的图形后端。必须在 SDL_CreateWindow 之前确定：
    //   OpenGL → SDL_WINDOW_OPENGL + 创建 GL 上下文（现有行为）；
    //   Vulkan → SDL_WINDOW_VULKAN、不创建 GL 上下文（surface/swapchain 由 Vulkan 后端负责）。
    // 由 Application 按选中的后端填写；直接建窗时默认 OpenGL 以保持旧行为。
    GraphicsApi api = GraphicsApi::OpenGL;
};

// 窗口接口。上层（Application / Game）只依赖这个类，
// 不依赖 SDL，也不需要知道窗口句柄长什么样。
//
// 实现放在 platform/backend/SDLWindow.cpp —— 那是全仓库唯一 include <SDL3/SDL.h> 的地方。
class IWindow {
public:
    virtual ~IWindow() = default;

    // 把操作系统积压的事件收集到内部队列。每帧调用一次。
    virtual void PollEvents() = 0;

    // 从队列取出一个事件；队列为空时返回 nullptr。
    // 返回 unique_ptr 而不是 Event 值：Event 是多态基类，按值返回会发生对象切片，
    // 派生类的数据（按键、尺寸）会全部丢失。
    [[nodiscard]] virtual std::unique_ptr<Event> PollEvent() = 0;

    // 交换前后缓冲，把这一帧画完的内容显示到屏幕。
    // OpenGL：SDL_GL_SwapWindow；Vulkan：**空操作**（提交与呈现由 VKDevice::EndFrame 完成）。
    virtual void SwapBuffers() = 0;

    // 请求关闭：游戏代码调它（比如按了 ESC）。
    virtual void RequestClose() = 0;

    // 是否该退出：OS 点叉、Alt+F4、或 RequestClose 之后为 true。
    [[nodiscard]] virtual bool ShouldClose() const = 0;

    // 逻辑像素尺寸（不含 DPI 缩放）。窗口最小化时可能是 0，调用方要判空。
    [[nodiscard]] virtual Extent2D Size() const = 0;

    // 窗口所在显示器的刷新率（Hz）。未知时返回 0。
    //
    // 为什么需要它：vsync 只保证"不撕裂"，**不能**把帧率钉在刷新率上。
    // 实测（build_check/swap_probe）：帧内 CPU 工作 3ms 时，SwapBuffers 只阻塞到
    // 下一个 vblank，于是一个刷新周期里能挤进两次提交——165Hz 的台面跑出 330fps，
    // 多渲染的那一遍被覆盖丢弃，纯属浪费。要避免它，上层必须知道刷新率来自行限帧。
    [[nodiscard]] virtual float DisplayRefreshRate() const = 0;

    // 开/关 Unicode 文本输入（TextInputEvent）。
    //
    // 为什么需要这个开关，而不是一直开着：
    // SDL3 默认**不发送**文本输入事件，必须显式开启；但开启之后，
    // 在某些平台上输入法会被激活，从而吞掉一部分按键事件——
    // 玩家切到中文输入法时 WASD 就会失灵。所以：
    //   游戏主循环里关闭（只收按键），
    //   需要打字时（输入名字、聊天框）临时打开，结束后关闭。
    virtual void SetTextInputEnabled(bool enabled) = 0;

    // 本窗口创建时绑定的图形后端（= WindowDesc.api）。
    [[nodiscard]] virtual GraphicsApi Api() const noexcept = 0;

    // 创建窗口时请求的垂直同步（WindowDesc.vsync）。
    // 图形后端据此选择呈现模式（Vulkan：true → FIFO，false → IMMEDIATE/MAILBOX，不可用回落 FIFO）；
    // OpenGL 的 SwapInterval 已在窗口构造时按同一字段设置。
    [[nodiscard]] virtual bool VsyncEnabled() const noexcept = 0;

    // 查询 GL 函数地址。放在窗口接口上，是为了让 render 层不需要认识 SDL：
    // GL 后端只通过这个函数拿 glad 需要的指针。非 OpenGL 窗口返回 nullptr。
    virtual void* GetProcAddress(const char* name) = 0;

    // ---- Vulkan 后端专用（SDL 细节封装在 platform/backend 内，不泄漏到上层）----
    //
    // 用本窗口创建 VkSurfaceKHR。instance 是 VkInstance（按 void* 传递避免头文件依赖），
    // 成功时把 VkSurfaceKHR 写入 *outSurface（同样按 void* 传递）。
    // 非 Vulkan 窗口、参数为空或 SDL 调用失败时返回 false 并写错误日志。
    virtual bool CreateVulkanSurface(void* instance, void** outSurface) = 0;

    // 销毁 CreateVulkanSurface 创建出来的 surface。
    // 必须在销毁窗口之前、VkInstance 仍然有效时调用。
    virtual void DestroyVulkanSurface(void* instance, void* surface) = 0;

    // 原生句柄（SDL_Window*）。给需要直接和窗口系统打交道的模块用，
    // 例如编辑器的 ImGui 后端。普通游戏代码不应调用。
    [[nodiscard]] virtual void* NativeHandle() const = 0;

    // 当前窗口绑定的 OpenGL 上下文句柄（不透明指针，仅转交 GL 相关模块用，
    // 例如 ImGui_ImplSDL3_InitForOpenGL 的第二个参数）。
    // 非 OpenGL 窗口（Vulkan）返回 nullptr。普通游戏代码不应调用。
    [[nodiscard]] virtual void* GLContextHandle() const noexcept { return nullptr; }

    // ---- 原始平台事件旁路（给 ImGui 后端等需要看原始事件的模块用）----
    // 回调在 PollEvents() 里每条事件转发一次，先于引擎 Event 的转换；user 原样带回。
    // 未设置时无任何额外开销。SDK/平台事件类型以 void* 传递，本接口不认识它，
    // 只有平台后端的实现才知道它实际是什么类型。
    using RawEventListener = void (*)(void* user, const void* rawEvent);
    virtual void SetRawEventListener(RawEventListener listener, void* user) {
        (void)listener;
        (void)user;
    }
};

// 工厂函数。返回具体实现由 platform/backend 决定，调用方只拿到接口。
// 创建失败返回 nullptr（例如 SDL 初始化失败），由调用方决定如何报错。
[[nodiscard]] std::unique_ptr<IWindow> CreateWindow(const WindowDesc& desc);

} // namespace gs
