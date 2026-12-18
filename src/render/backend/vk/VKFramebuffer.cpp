#include "render/backend/vk/VKFramebuffer.h"

#include "core/Log.h"
#include "render/backend/vk/VKDevice.h"

namespace gs {
namespace vk {

// ---- VKColorAttachment ----

void VKColorAttachment::Bind(u32 slot) const {
    GS_UNUSED(slot);
}

int VKColorAttachment::Width() const noexcept {
    return m_Owner != nullptr ? m_Owner->Width() : 0;
}

int VKColorAttachment::Height() const noexcept {
    return m_Owner != nullptr ? m_Owner->Height() : 0;
}

bool VKColorAttachment::IsValid() const noexcept {
    return m_Owner != nullptr && m_Owner->IsValid();
}

// ---- VKFramebuffer ----

VKFramebuffer::VKFramebuffer(VKContext& context, VKDevice& device) noexcept
    : m_Context(&context), m_Device(&device) {}

VKFramebuffer::~VKFramebuffer() {
    // 不能直接销毁：上一帧可能还在 GPU 上使用这张图像 / render pass / framebuffer。
    DeferDestroyResources();
    m_Attachment.reset();
    m_Context = nullptr;
    m_Device = nullptr;
}

bool VKFramebuffer::Init(const FramebufferDesc& desc) {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE ||
        m_Context->Allocator() == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Framebuffer: Vulkan 上下文未就绪，无法创建离屏目标");
        return false;
    }
    if (desc.width <= 0 || desc.height <= 0) {
        GS_LOG_ERROR("Framebuffer: 尺寸非法 ({}x{})", desc.width, desc.height);
        return false;
    }

    // 颜色格式对应 GL 的 GL_RGBA8 / GL_SRGB8_ALPHA8。
    m_Format = desc.sRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;

    // 离屏图像既要作颜色附件写入（render pass），又要作 blit 源给 Presenter；
    // 缺任何一项都会在首次使用时出错，提前查清并给出明确原因。
    VkFormatProperties formatProps{};
    vkGetPhysicalDeviceFormatProperties(m_Context->PhysicalDevice(), m_Format, &formatProps);
    const VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT;
    if ((formatProps.optimalTilingFeatures & need) != need) {
        GS_LOG_ERROR("Framebuffer: 设备格式 {} 不支持离屏颜色附件 + Blit 源"
                     "（optimalTilingFeatures 0x{:X}）",
                     FormatName(m_Format), static_cast<u32>(formatProps.optimalTilingFeatures));
        return false;
    }

    // 附件包装只建一次：Resize 后指针保持稳定，Width/Height 委托给本对象自动跟随。
    m_Attachment = std::make_shared<VKColorAttachment>(*this);
    if (!CreateResources(desc.width, desc.height)) {
        DeferDestroyResources();
        m_Attachment.reset();
        return false;
    }

    GS_LOG_INFO("Framebuffer 已创建: {}x{}（{}）", m_Width, m_Height,
                desc.filter == TextureFilter::Nearest ? "Nearest" : "Linear");
    return true;
}

void VKFramebuffer::Bind() const {
    // 跳帧（最小化等 BeginFrame 未开始的帧）：静默跳过，不刷"绑定失败"警告——
    // 窗口不可见时没有画面要画，恢复后的下一帧会照常 Bind。
    if (!IsValid() || m_Device == nullptr || !m_Device->InFrame()) {
        return;
    }
    // loadOp=CLEAR 用设备当前清屏色：给 pass 一个确定的起点（Clear() 在 pass 内还会再清一次）。
    VkClearValue clearValue{};
    const Color& color = m_Device->ClearColor();
    clearValue.color = {{color.r, color.g, color.b, color.a}};
    if (!m_Device->BeginOffscreenPass(m_RenderPass, m_Format, m_Framebuffer, Extent(), clearValue)) {
        GS_LOG_WARN("Framebuffer: 绑定离屏目标失败（不在帧内录制？本帧后续绘制会落到交换链上）");
    }
}

void VKFramebuffer::Unbind() const {
    if (m_Device != nullptr) {
        m_Device->EndOffscreenPass();
    }
}

bool VKFramebuffer::Resize(int width, int height) {
    if (width <= 0 || height <= 0) {
        GS_LOG_ERROR("Framebuffer::Resize: 尺寸非法 ({}x{})", width, height);
        return false;
    }
    if (width == m_Width && height == m_Height) {
        return true;
    }
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return false;
    }

    // 旧图像可能正被在飞的帧引用：整组交给延迟删除队列，然后重建新的一组。
    DeferDestroyResources();
    if (!CreateResources(width, height)) {
        DeferDestroyResources();
        return false;
    }
    GS_LOG_INFO("Framebuffer 已重建: {}x{}", m_Width, m_Height);
    return true;
}

const ITexture* VKFramebuffer::ColorAttachment() const {
    return m_Attachment.get();
}

bool VKFramebuffer::IsValid() const noexcept {
    return m_Context != nullptr && m_Framebuffer != VK_NULL_HANDLE && m_ImageView != VK_NULL_HANDLE &&
           m_Image != VK_NULL_HANDLE && m_RenderPass != VK_NULL_HANDLE && m_Attachment != nullptr;
}

bool VKFramebuffer::CreateResources(int width, int height) {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return false;
    }
    const VkDevice device = m_Context->Device();
    const VmaAllocator allocator = m_Context->Allocator();

    // ---- render pass：单 subpass、单颜色附件 ----
    if (m_RenderPass == VK_NULL_HANDLE) {
        VkAttachmentDescription color{};
        color.format = m_Format;
        color.samples = VK_SAMPLE_COUNT_1_BIT;
        // 每次进入都清屏：既给首帧（旧布局 UNDEFINED 的内容未定义）一个确定起点，
        // 也与 GL 侧"Clear() 才清屏"的直觉兼容（Clear() 在 pass 内仍会再清一次，无副作用）。
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        // 唯一消费者是 Presenter 的 vkCmdBlitImage：离开 pass 就转到 TRANSFER_SRC。
        color.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

        VkAttachmentReference colorRef{};
        colorRef.attachment = 0;
        colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorRef;

        // 外部（之前的帧 / 提交）的写入 → 本 pass 的颜色写入。dstStageMask 与 Presenter
        // 结束后显式 barrier 的 srcStage 对齐在 COLOR_ATTACHMENT_OUTPUT。
        VkSubpassDependency dependency{};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.srcAccessMask = 0;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo passInfo{};
        passInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        passInfo.attachmentCount = 1;
        passInfo.pAttachments = &color;
        passInfo.subpassCount = 1;
        passInfo.pSubpasses = &subpass;
        passInfo.dependencyCount = 1;
        passInfo.pDependencies = &dependency;
        if (!GS_VK_CHECK(vkCreateRenderPass(device, &passInfo, nullptr, &m_RenderPass),
                         "vkCreateRenderPass(离屏)")) {
            m_RenderPass = VK_NULL_HANDLE;
            return false;
        }
    }

    // ---- 颜色附件图像（显存内，VMA 分配）----
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = m_Format;
    imageInfo.extent = {static_cast<u32>(width), static_cast<u32>(height), 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    // COLOR_ATTACHMENT：render pass 的附件；TRANSFER_SRC：离开 pass 后作 Presenter 的 blit 源。
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    // 离屏目标只活在显存：CPU 不直接读写（读取要走 Presenter 的 blit 或将来的回读）。
    allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (!GS_VK_CHECK(vmaCreateImage(allocator, &imageInfo, &allocInfo, &m_Image, &m_Allocation,
                                    nullptr),
                     "vmaCreateImage(离屏)")) {
        m_Image = VK_NULL_HANDLE;
        m_Allocation = VK_NULL_HANDLE;
        return false;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = m_Image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = m_Format;
    viewInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
    viewInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
    viewInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
    viewInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = 1;
    if (!GS_VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &m_ImageView),
                     "vkCreateImageView(离屏)")) {
        m_ImageView = VK_NULL_HANDLE;
        return false;
    }

    // ---- framebuffer ----
    VkFramebufferCreateInfo framebufferInfo{};
    framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebufferInfo.renderPass = m_RenderPass;
    framebufferInfo.attachmentCount = 1;
    framebufferInfo.pAttachments = &m_ImageView;
    framebufferInfo.width = static_cast<u32>(width);
    framebufferInfo.height = static_cast<u32>(height);
    framebufferInfo.layers = 1;
    if (!GS_VK_CHECK(vkCreateFramebuffer(device, &framebufferInfo, nullptr, &m_Framebuffer),
                     "vkCreateFramebuffer(离屏)")) {
        m_Framebuffer = VK_NULL_HANDLE;
        return false;
    }

    m_Width = width;
    m_Height = height;
    return true;
}

void VKFramebuffer::DeferDestroyResources() {
    VkFramebuffer framebuffer = m_Framebuffer;
    VkRenderPass renderPass = m_RenderPass;
    VkImageView imageView = m_ImageView;
    VkImage image = m_Image;
    VmaAllocation allocation = m_Allocation;
    m_Framebuffer = VK_NULL_HANDLE;
    m_RenderPass = VK_NULL_HANDLE;
    m_ImageView = VK_NULL_HANDLE;
    m_Image = VK_NULL_HANDLE;
    m_Allocation = VK_NULL_HANDLE;
    m_Width = 0;
    m_Height = 0;

    if (framebuffer == VK_NULL_HANDLE && renderPass == VK_NULL_HANDLE &&
        imageView == VK_NULL_HANDLE && image == VK_NULL_HANDLE) {
        return;
    }
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        // 设备已经销毁：这些句柄随它一起消失了，不需要（也不能）再销毁。
        return;
    }

    // 只捕获句柄与上下文指针，不捕获 this：延迟回调可能在本对象析构之后才执行。
    const VkDevice device = m_Context->Device();
    const VmaAllocator allocator = m_Context->Allocator();
    m_Context->DeferDestroy([device, allocator, framebuffer, renderPass, imageView, image,
                             allocation]() {
        // 依赖顺序：framebuffer 引用 pass + view，view 引用 image。
        if (framebuffer != VK_NULL_HANDLE) {
            vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
        if (renderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, renderPass, nullptr);
        }
        if (imageView != VK_NULL_HANDLE) {
            vkDestroyImageView(device, imageView, nullptr);
        }
        if (image != VK_NULL_HANDLE) {
            vmaDestroyImage(allocator, image, allocation);
        }
    });
}

} // namespace vk
} // namespace gs
