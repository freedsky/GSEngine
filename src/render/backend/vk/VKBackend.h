#pragma once

#include <memory>

#include "render/GraphicsBackend.h"
#include "render/backend/vk/IVulkanInterop.h"

namespace gs {

namespace vk {
class VKContext;
class VKDevice;
} // namespace vk

// Vulkan 后端：实现 IGraphicsBackend，把 VKContext（实例/设备/交换链/帧槽）与
// VKDevice（IDevice）收编到与 GLBackend 相同的接口后面。
// volk / VMA / Vulkan 头只出现在 render/backend/vk/ 的 .cpp 与内部头里，本头文件不出现任何 Vulkan 类型。
//
// 里程碑：M3 完成设备与清屏（Clear / 交换链 / 呈现）；
// 纹理/着色器/缓冲/渲染器/离屏 FBO 在 M4–M5 接入后由这里的工厂方法返回真实对象。
class VKBackend final : public IGraphicsBackend, public IVulkanInterop {
public:
    // 构造/析构必须在 .cpp 里定义：成员 unique_ptr 指向的 VKContext / VKDevice 在本头文件里不完整。
    VKBackend();
    ~VKBackend() override;

    VKBackend(const VKBackend&) = delete;
    VKBackend& operator=(const VKBackend&) = delete;

    [[nodiscard]] GraphicsApi Api() const noexcept override { return GraphicsApi::Vulkan; }
    [[nodiscard]] const char* Name() const noexcept override { return "Vulkan"; }

    [[nodiscard]] bool Init(IWindow& window) override;
    void Shutdown() override;

    [[nodiscard]] IDevice* Device() noexcept override;

    [[nodiscard]] std::shared_ptr<ITexture> CreateTexture(const Image& image,
                                                          const TextureDesc& desc) override;
    [[nodiscard]] std::shared_ptr<ITexture> CreateEmptyTexture(int width, int height,
                                                               const TextureDesc& desc) override;
    [[nodiscard]] std::unique_ptr<IShader> CreateShader(const ShaderSource& source) override;
    [[nodiscard]] std::unique_ptr<IFramebuffer> CreateFramebuffer(
        const FramebufferDesc& desc) override;
    [[nodiscard]] std::unique_ptr<IPresenter> CreatePresenter() override;
    [[nodiscard]] std::unique_ptr<IRenderer2D> CreateRenderer2D(
        const ShaderSource& spriteShader) override;
    [[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(
        const ShaderSource& meshShader, const ShaderSource* instancedShader) override;
    [[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(
        const ShaderSource& meshShader, const ShaderSource* instancedShader,
        const ShaderSource* shadowDepthShader, const ShaderSource* shadowDebugShader,
        const Renderer3DPostShaders* postShaders = nullptr) override;
    [[nodiscard]] std::shared_ptr<IVertexBuffer> CreateVertexBuffer(BufferUsage usage) override;
    [[nodiscard]] std::shared_ptr<IIndexBuffer> CreateIndexBuffer(BufferUsage usage) override;
    [[nodiscard]] std::shared_ptr<IVertexArray> CreateVertexArray() override;
    [[nodiscard]] std::shared_ptr<IUniformBuffer> CreateUniformBuffer(
        u32 sizeBytes, BufferUsage usage) override;

    // ---- IVulkanInterop ----
    [[nodiscard]] bool QueryInitInfo(IVulkanInterop::InitInfo& out) override;
    [[nodiscard]] unsigned long long SwapchainGeneration() const override;
    [[nodiscard]] bool WaitIdle() override;
    [[nodiscard]] void* FrameCommandBuffer() override;
    [[nodiscard]] void* EnsureDrawPass() override;
    [[nodiscard]] bool GetTexturePreview(const ITexture* texture, void** imageView,
                                         int* layout) override;

private:
    // 声明顺序即销毁顺序的逆序：先销毁设备（等 GPU 空闲、销毁默认 pass），
    // 再销毁上下文（交换链 → surface → 设备 → 实例）。
    std::unique_ptr<vk::VKContext> m_Context;
    std::unique_ptr<vk::VKDevice> m_Device;
};

} // namespace gs
