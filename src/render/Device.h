#pragma once

#include <memory>

#include "core/Color.h"
#include "core/Types.h"

namespace gs {

class IWindow;

// 渲染设备接口。M0 只负责"帧"和"清屏"；
// 纹理、着色器、缓冲的创建留到 M1 再扩展，避免接口一次长得太大。
//
// 实现放在各图形后端目录里（OpenGL：render/backend/gl/GLDevice.cpp，
// Vulkan：render/backend/vk/VKDevice.cpp）。上层（Application / Game）只依赖本接口。
//
// 设备由 IGraphicsBackend 拥有并创建（见 render/GraphicsBackend.h）：
// 先选后端、Init(window)，再通过 IGraphicsBackend::Device() 取用。
// 不再提供全局 CreateDevice()——设备不能脱离后端单独存在。
class IDevice {
public:
    virtual ~IDevice() = default;

    // 绑定窗口、加载 GL 函数、设置初始状态（混合、深度测试、视口）。
    // 返回 false 表示初始化失败（glad 加载失败、GL 版本过低等），不抛异常。
    [[nodiscard]] virtual bool Init(IWindow& window) = 0;
    virtual void Shutdown() = 0;

    // 一帧的开始/结束。
    // M0：BeginFrame 暂时不做事；EndFrame 交换缓冲。
    // M2：**虚拟分辨率不在这里**——离屏 FBO 由 Application 编排
    //     （Bind → 渲染 → Unbind → Present），Device 只负责交换缓冲。
    //     这样 Presenter 可以被别处复用（例如渲染到多个目标、UI pass）。
    virtual void BeginFrame() = 0;
    virtual void EndFrame() = 0;

    // 清屏色是设备状态，设置一次、每帧 Clear 时使用。
    // 这样 Application 可以在帧首统一设置，而不必让每个 Layer 都传颜色。
    virtual void SetClearColor(const Color& color) = 0;
    virtual void Clear() = 0;

    // 视口尺寸（物理像素）。手动设置，给将来渲染到 FBO 用。
    virtual void SetViewport(Extent2D size) = 0;

    // 窗口尺寸变化的通知。实现里通常转调 SetViewport。
    // 两个函数分开，是因为 M2 之后"窗口尺寸"和"渲染目标尺寸"不再相等：
    // 游戏渲染到 320×240，窗口可能是 1280×720。
    virtual void OnResize(Extent2D size) = 0;
};

} // namespace gs
