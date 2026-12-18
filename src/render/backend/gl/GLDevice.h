#pragma once

#include "render/Device.h"

namespace gs {

// IDevice 的 OpenGL 3.3 Core 实现。
// 全仓库只有 render/backend/gl/ 下的 .cpp 允许 include <glad/glad.h>，
// 这个头文件本身不出现任何 GL 类型。
class GLDevice final : public IDevice {
public:
    GLDevice() = default;
    ~GLDevice() override;

    GLDevice(const GLDevice&) = delete;
    GLDevice& operator=(const GLDevice&) = delete;

    [[nodiscard]] bool Init(IWindow& window) override;
    void Shutdown() override;

    void BeginFrame() override;
    void EndFrame() override;

    void SetClearColor(const Color& color) override;
    void Clear() override;

    void SetViewport(Extent2D size) override;
    void OnResize(Extent2D size) override;

private:
    // 用指针而不是引用：Init 之前可能没有窗口，指针可以为空。
    IWindow* m_Window = nullptr;

    // 清屏色与视口是设备状态，避免每帧从上层反复传参。
    Color m_ClearColor = Color::Black();
    Extent2D m_Viewport{};

    bool m_Initialized = false;
};

} // namespace gs
