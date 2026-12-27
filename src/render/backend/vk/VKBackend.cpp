#include "render/backend/vk/VKBackend.h"
#include "render/backend/vk/VKSwapchain.h"
#include "render/backend/vk/VKFramebuffer.h"
#include "render/backend/vk/VKTexture.h"

#include "core/Log.h"
#include "platform/Window.h"
#include "render/Buffer.h"
#include "render/Device.h"
#include "render/Framebuffer.h"
#include "render/Presenter.h"
#include "render/Renderer2D.h"
#include "render/Renderer3D.h"
#include "render/Shader.h"
#include "render/Texture.h"
#include "render/UniformBuffer.h"
#include "render/backend/vk/VKBuffer.h"
#include "render/backend/vk/VKCommon.h"
#include "render/backend/vk/VKDevice.h"
#include "render/backend/vk/VKFramebuffer.h"
#include "render/backend/vk/VKPresenter.h"
#include "render/backend/vk/VKRenderer2D.h"
#include "render/backend/vk/VKRenderer3D.h"
#include "render/backend/vk/VKShader.h"
#include "render/backend/vk/VKTexture.h"
#include "render/backend/vk/VKUniformBuffer.h"

#include <memory>

namespace gs {

VKBackend::VKBackend() = default;

VKBackend::~VKBackend() {
    Shutdown();
}

bool VKBackend::Init(IWindow& window) {
    if (m_Device != nullptr || m_Context != nullptr) {
        // 重复 Init：按旧状态收尾再重建，保证行为确定。
        Shutdown();
    }

    // 窗口的创建方式必须与后端匹配：Vulkan 后端需要一个带 SDL_WINDOW_VULKAN 的窗口
    // （且没有 GL 上下文）。这一步失败说明调用方选错了 WindowDesc.api，属于接线错误。
    if (window.Api() != GraphicsApi::Vulkan) {
        GS_LOG_ERROR("VKBackend::Init: 窗口不是以 Vulkan 方式创建的（当前 {}）",
                     ToString(window.Api()));
        return false;
    }

    auto context = std::make_unique<vk::VKContext>();
    if (!context->Init(window)) {
        // 原因已由 VKContext 写入日志；Init 内部失败时会自行清理。
        return false;
    }

    auto device = std::make_unique<vk::VKDevice>(*context);
    if (!device->Init(window)) {
        context->Shutdown();
        return false;
    }

    m_Context = std::move(context);
    m_Device = std::move(device);
    return true;
}

void VKBackend::Shutdown() {
    if (m_Device != nullptr) {
        m_Device->Shutdown();
        m_Device.reset();
    }
    if (m_Context != nullptr) {
        m_Context->Shutdown();
        m_Context.reset();
    }
}

IDevice* VKBackend::Device() noexcept {
    return m_Device.get();
}

// ---- 资源工厂 ----
//
// M4 接入离屏 FBO 与 Presenter；M5 接入纹理 / 着色器 / 缓冲 / 顶点数组与 2D 渲染器。
// 创建失败返回 nullptr（原因已写入日志），与 GL 后端保持同构。

std::shared_ptr<ITexture> VKBackend::CreateTexture(const Image& image, const TextureDesc& desc) {
    if (m_Context == nullptr || !m_Context->IsValid()) {
        GS_LOG_ERROR("Vulkan 后端: CreateTexture 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateTexture(*m_Context, image, desc);
}

std::shared_ptr<ITexture> VKBackend::CreateEmptyTexture(int width, int height,
                                                        const TextureDesc& desc) {
    if (m_Context == nullptr) {
        GS_LOG_ERROR("Vulkan 后端: CreateEmptyTexture 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateEmptyTexture(*m_Context, width, height, desc);
}

std::unique_ptr<IShader> VKBackend::CreateShader(const ShaderSource& source) {
    if (m_Context == nullptr || !m_Context->IsValid()) {
        GS_LOG_ERROR("Vulkan 后端: CreateShader 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateShader(*m_Context, source);
}

std::unique_ptr<IFramebuffer> VKBackend::CreateFramebuffer(const FramebufferDesc& desc) {
    if (m_Context == nullptr || m_Device == nullptr) {
        GS_LOG_ERROR("Vulkan 后端: CreateFramebuffer 时后端尚未初始化");
        return nullptr;
    }
    auto framebuffer = std::make_unique<vk::VKFramebuffer>(*m_Context, *m_Device);
    if (!framebuffer->Init(desc)) {
        return nullptr;   // 原因已由 VKFramebuffer::Init 写入日志
    }
    return framebuffer;
}

std::unique_ptr<IPresenter> VKBackend::CreatePresenter() {
    if (m_Context == nullptr || m_Device == nullptr) {
        GS_LOG_ERROR("Vulkan 后端: CreatePresenter 时后端尚未初始化");
        return nullptr;
    }
    auto presenter = std::make_unique<vk::VKPresenter>(*m_Context, *m_Device);
    if (!presenter->IsValid()) {
        return nullptr;   // 原因已由 VKPresenter 构造函数写入日志
    }
    return presenter;
}

std::unique_ptr<IRenderer2D> VKBackend::CreateRenderer2D(const ShaderSource& spriteShader) {
    if (m_Context == nullptr || !m_Context->IsValid() || m_Device == nullptr) {
        GS_LOG_ERROR("Vulkan 后端: CreateRenderer2D 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateRenderer2D(*m_Context, *m_Device, spriteShader);
}

std::unique_ptr<IRenderer3D> VKBackend::CreateRenderer3D(const ShaderSource& meshShader,
                                                         const ShaderSource* instancedShader) {
    if (m_Context == nullptr || !m_Context->IsValid() || m_Device == nullptr) {
        GS_LOG_ERROR("Vulkan 后端: CreateRenderer3D 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateRenderer3D(*m_Context, *m_Device, meshShader, instancedShader);
}

std::unique_ptr<IRenderer3D> VKBackend::CreateRenderer3D(
    const ShaderSource& meshShader, const ShaderSource* instancedShader,
    const ShaderSource* shadowDepthShader, const ShaderSource* shadowDebugShader,
    const Renderer3DPostShaders* postShaders) {
    if (m_Context == nullptr || !m_Context->IsValid() || m_Device == nullptr) {
        GS_LOG_ERROR("Vulkan 后端: CreateRenderer3D 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateRenderer3D(*m_Context, *m_Device, meshShader, instancedShader,
                                shadowDepthShader, shadowDebugShader, postShaders);
}

std::shared_ptr<IVertexBuffer> VKBackend::CreateVertexBuffer(BufferUsage usage) {
    if (m_Context == nullptr || !m_Context->IsValid()) {
        GS_LOG_ERROR("Vulkan 后端: CreateVertexBuffer 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateVertexBuffer(*m_Context, usage);
}

std::shared_ptr<IIndexBuffer> VKBackend::CreateIndexBuffer(BufferUsage usage) {
    if (m_Context == nullptr || !m_Context->IsValid()) {
        GS_LOG_ERROR("Vulkan 后端: CreateIndexBuffer 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateIndexBuffer(*m_Context, usage);
}

std::shared_ptr<IVertexArray> VKBackend::CreateVertexArray() {
    if (m_Context == nullptr || !m_Context->IsValid()) {
        GS_LOG_ERROR("Vulkan 后端: CreateVertexArray 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateVertexArray(*m_Context);
}

std::shared_ptr<IUniformBuffer> VKBackend::CreateUniformBuffer(u32 sizeBytes, BufferUsage usage) {
    if (m_Context == nullptr || !m_Context->IsValid()) {
        GS_LOG_ERROR("Vulkan 后端: CreateUniformBuffer 时后端尚未初始化");
        return nullptr;
    }
    return vk::CreateUniformBuffer(*m_Context, sizeBytes, usage);
}

bool VKBackend::QueryInitInfo(IVulkanInterop::InitInfo& out) {
    if (m_Context == nullptr || !m_Context->IsValid() || m_Device == nullptr) {
        return false;
    }
    out.instance = m_Context->Instance();
    out.physicalDevice = m_Context->PhysicalDevice();
    out.device = m_Context->Device();
    out.graphicsQueueFamily = m_Context->GraphicsFamily();
    out.graphicsQueue = m_Context->GraphicsQueue();
    vk::VKSwapchain* swapchain = m_Context->Swapchain();
    out.imageCount = swapchain != nullptr ? swapchain->ImageCount() : 0;
    out.minImageCount = out.imageCount;
    VkFormat format = VK_FORMAT_UNDEFINED;
    out.defaultRenderPass = m_Device->GetOrCreateDefaultRenderPass(&format);
    return out.defaultRenderPass != nullptr && out.imageCount >= 2;
}

unsigned long long VKBackend::SwapchainGeneration() const {
    return m_Context != nullptr ? m_Context->SwapchainGeneration() : 0;
}

bool VKBackend::WaitIdle() {
    return m_Context != nullptr && m_Context->WaitIdle();
}

void* VKBackend::FrameCommandBuffer() {
    return m_Device != nullptr ? m_Device->FrameCommandBuffer() : nullptr;
}

void* VKBackend::EnsureDrawPass() {
    return m_Device != nullptr ? m_Device->EnsureDrawPass() : nullptr;
}

bool VKBackend::GetTexturePreview(const ITexture* texture, void** imageView, int* layout) {
    if (texture == nullptr) {
        return false;
    }
    if (const auto* attachment = dynamic_cast<const vk::VKColorAttachment*>(texture)) {
        const vk::VKFramebuffer* framebuffer = attachment->Owner();
        if (framebuffer == nullptr || framebuffer->ImageView() == VK_NULL_HANDLE) {
            return false;
        }
        // 只有声明 sampleable 的离屏目标才会在 pass 结束转入 SHADER_READ_ONLY；
        // 其余目标的实际布局是 COLOR_ATTACHMENT，拿来给 ImGui 采样属于布局不匹配。
        if (!framebuffer->Sampleable()) {
            return false;
        }
        if (imageView != nullptr) {
            *imageView = reinterpret_cast<void*>(framebuffer->ImageView());
        }
        if (layout != nullptr) {
            *layout = static_cast<int>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        return true;
    }
    if (const auto* vkTexture = dynamic_cast<const vk::VKTexture*>(texture)) {
        if (vkTexture->ImageView() == VK_NULL_HANDLE) {
            return false;
        }
        if (imageView != nullptr) {
            *imageView = reinterpret_cast<void*>(vkTexture->ImageView());
        }
        if (layout != nullptr) {
            *layout = static_cast<int>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        return true;
    }
    return false;
}

} // namespace gs
