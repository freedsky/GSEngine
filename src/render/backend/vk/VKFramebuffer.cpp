#include "render/backend/vk/VKFramebuffer.h"

#include <cstring>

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

TextureFormat VKColorAttachment::Format() const noexcept {
    return m_Owner != nullptr ? m_Owner->ColorFormat() : TextureFormat::RGBA8;
}

// ---- VKFramebuffer ----

// ---- VKDepthAttachment ----

void VKDepthAttachment::Bind(u32 slot) const {
    GS_UNUSED(slot);
}

int VKDepthAttachment::Width() const noexcept {
    return m_Owner != nullptr ? m_Owner->Width() : 0;
}

int VKDepthAttachment::Height() const noexcept {
    return m_Owner != nullptr ? m_Owner->Height() : 0;
}

bool VKDepthAttachment::IsValid() const noexcept {
    return m_Owner != nullptr && m_Owner->IsValid() && m_Owner->HasDepth();
}

VKFramebuffer::VKFramebuffer(VKContext& context, VKDevice& device) noexcept
    : m_Context(&context), m_Device(&device) {}

VKFramebuffer::~VKFramebuffer() {
    // 不能直接销毁：上一帧可能还在 GPU 上使用这些图像 / render pass / framebuffer。
    DeferDestroyResources();
    m_Attachment.reset();
    m_DepthAttachment.reset();
    m_Context = nullptr;
    m_Device = nullptr;
}

VkFormat VKFramebuffer::PickDepthFormat() const {
    if (m_Context == nullptr) {
        return VK_FORMAT_UNDEFINED;
    }
    // 桌面显卡都支持 D32_SFLOAT；少数移动/老设备只有 D24_UNORM_S8_UINT，作为回退。
    const VkFormat candidates[] = {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT};
    for (const VkFormat candidate : candidates) {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(m_Context->PhysicalDevice(), candidate, &props);
        if ((props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0) {
            return candidate;
        }
    }
    GS_LOG_ERROR("Framebuffer: 设备不支持任何可用的深度附件格式（D32_SFLOAT / D24_UNORM_S8_UINT）");
    return VK_FORMAT_UNDEFINED;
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
    if (desc.colorFormat != TextureFormat::RGBA8 && desc.colorFormat != TextureFormat::RGBA16F) {
        GS_LOG_ERROR("Framebuffer: 不支持的颜色格式（{}；仅 RGBA8 / RGBA16F）",
                     static_cast<int>(desc.colorFormat));
        return false;
    }
    if (desc.depthSampleable && !desc.depth) {
        GS_LOG_ERROR("Framebuffer: depthSampleable=true 需要同时 depth=true");
        return false;
    }

    // 颜色格式：RGBA8 对应 GL_RGBA8/SRGB8_ALPHA8；RGBA16F 为 HDR 目标（忽略 sRGB 标志）。
    m_ColorFormat = desc.colorFormat;
    if (desc.colorFormat == TextureFormat::RGBA16F) {
        m_Format = VK_FORMAT_R16G16B16A16_SFLOAT;
    } else {
        m_Format = desc.sRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    }

    // 离屏图像既要作颜色附件写入（render pass），又要作 blit 源给 Presenter；
    // 缺任何一项都会在首次使用时出错，提前查清并给出明确原因。
    VkFormatProperties formatProps{};
    vkGetPhysicalDeviceFormatProperties(m_Context->PhysicalDevice(), m_Format, &formatProps);
    const VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        (desc.sampleable ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT : 0u);
    if ((formatProps.optimalTilingFeatures & need) != need) {
        GS_LOG_ERROR("Framebuffer: 设备格式 {} 不支持离屏颜色附件 + Blit 源"
                     "（optimalTilingFeatures 0x{:X}）",
                     FormatName(m_Format), static_cast<u32>(formatProps.optimalTilingFeatures));
        return false;
    }

    // 可选深度附件（3D 需要；depth=false 时保持 M4–M6 的单颜色附件布局）。
    m_UseDepth = desc.depth;
    m_Sampleable = desc.sampleable;
    m_DepthSampleable = desc.depthSampleable && desc.depth;
    if (m_UseDepth) {
        m_DepthFormat = PickDepthFormat();
        if (m_DepthFormat == VK_FORMAT_UNDEFINED) {
            return false;
        }
        if (m_DepthSampleable) {
            VkFormatProperties depthProps{};
            vkGetPhysicalDeviceFormatProperties(m_Context->PhysicalDevice(), m_DepthFormat,
                                                &depthProps);
            if ((depthProps.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0) {
                GS_LOG_ERROR("Framebuffer: 深度格式 {} 不支持采样", FormatName(m_DepthFormat));
                return false;
            }
        }
    }

    // 附件包装只建一次：Resize 后指针保持稳定，Width/Height 委托给本对象自动跟随。
    m_Attachment = std::make_shared<VKColorAttachment>(*this);
    m_DepthAttachment = std::make_shared<VKDepthAttachment>(*this);
    if (!CreateResources(desc.width, desc.height)) {
        DeferDestroyResources();
        m_Attachment.reset();
        m_DepthAttachment.reset();
        return false;
    }

    GS_LOG_INFO("Framebuffer 已创建: {}x{}（{}，{}）", m_Width, m_Height,
                desc.filter == TextureFilter::Nearest ? "Nearest" : "Linear",
                m_UseDepth ? FormatName(m_DepthFormat) : "无深度");
    return true;
}

void VKFramebuffer::Bind() const {
    // 跳帧（最小化等 BeginFrame 未开始的帧）：静默跳过，不刷"绑定失败"警告——
    // 窗口不可见时没有画面要画，恢复后的下一帧会照常 Bind。
    if (!IsValid() || m_Device == nullptr || !m_Device->InFrame()) {
        return;
    }
    // loadOp=CLEAR 用设备当前清屏色：给 pass 一个确定的起点（Clear() 在 pass 内还会再清一次）。
    // 带深度时第 2 项是深度清屏值 1.0（RenderPass 的深度附件 loadOp 同样是 CLEAR）。
    VkClearValue clearValues[2]{};
    const Color& color = m_Device->ClearColor();
    clearValues[0].color = {{color.r, color.g, color.b, color.a}};
    clearValues[1].depthStencil.depth = 1.0f;
    clearValues[1].depthStencil.stencil = 0;

    const bool hasDepth = HasDepth();
    const u32 count = hasDepth ? 2u : 1u;
    if (!m_Device->BeginOffscreenPass(m_RenderPass, m_Format, m_Framebuffer, Extent(),
                                      clearValues, count, hasDepth)) {
        GS_LOG_WARN("Framebuffer: 绑定离屏目标失败（不在帧内录制？本帧后续绘制会落到交换链上）");
    }
}

void VKFramebuffer::Unbind() const {
    if (m_Device != nullptr) {
        m_Device->EndOffscreenPass();
    }
}

void VKFramebuffer::ClearDepth() const {
    if (!HasDepth() || m_Device == nullptr || !m_Device->InFrame()) {
        return;
    }
    // 只有当前打开的是本 FBO 的离屏 pass 时才能清它的深度附件；
    // 若此时尚未 Bind（或已 Unbind），静默跳过（调用顺序错误由上层日志暴露）。
    if (m_Device->CurrentPass() != m_RenderPass) {
        return;
    }
    m_Device->ClearDepthAttachment(1.0f);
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
    const bool depthOk = !m_UseDepth ||
                         (m_DepthImage != VK_NULL_HANDLE && m_DepthImageView != VK_NULL_HANDLE);
    return m_Context != nullptr && m_Framebuffer != VK_NULL_HANDLE &&
           m_ImageView != VK_NULL_HANDLE && m_Image != VK_NULL_HANDLE &&
           m_RenderPass != VK_NULL_HANDLE && m_Attachment != nullptr && depthOk;
}

bool VKFramebuffer::CreateResources(int width, int height) {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return false;
    }
    const VkDevice device = m_Context->Device();
    const VmaAllocator allocator = m_Context->Allocator();

    // ---- render pass：单 subpass；颜色附件 +（可选）深度附件 ----
    if (m_RenderPass == VK_NULL_HANDLE) {
        VkAttachmentDescription attachments[2]{};
        attachments[0].format = m_Format;
        attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
        // 每次进入都清屏：既给首帧（旧布局 UNDEFINED 的内容未定义）一个确定起点，
        // 也与 GL 侧"Clear() 才清屏"的直觉兼容（Clear() 在 pass 内仍会再清一次，无副作用）。
        attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        // 唯一消费者是 Presenter 的 vkCmdBlitImage：离开 pass 就转到 TRANSFER_SRC。
        attachments[0].finalLayout = m_Sampleable
                                          ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                          : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

        VkAttachmentReference colorRef{};
        colorRef.attachment = 0;
        colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorRef;

        // 外部（之前的帧 / 提交）的写入 → 本 pass 的写入。dstStageMask 与 Presenter
        // 结束后显式 barrier 的 srcStage 对齐在 COLOR_ATTACHMENT_OUTPUT。
        VkSubpassDependency dependency{};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.srcAccessMask = 0;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkAttachmentReference depthRef{};
        if (m_UseDepth) {
            attachments[1].format = m_DepthFormat;
            attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
            // 深度只做遮挡测试时 storeOp DONT_CARE（不可采样）；depthSampleable 时需保留内容
            // 并转到只读布局供后续 pass 采样。
            attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[1].storeOp = m_DepthSampleable ? VK_ATTACHMENT_STORE_OP_STORE
                                                       : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[1].finalLayout = m_DepthSampleable
                                             ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                             : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

            depthRef.attachment = 1;
            depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            subpass.pDepthStencilAttachment = &depthRef;

            dependency.srcStageMask |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                       VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            dependency.dstStageMask |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                       VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            dependency.dstAccessMask |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            if (m_DepthSampleable) {
                dependency.srcStageMask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
                dependency.srcAccessMask |= VK_ACCESS_SHADER_READ_BIT;
            }
        }

        VkRenderPassCreateInfo passInfo{};
        passInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        passInfo.attachmentCount = m_UseDepth ? 2u : 1u;
        passInfo.pAttachments = attachments;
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
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                      (m_Sampleable ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u);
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

    // ---- 可选深度附件图像（只做深度测试，usage 仅 DEPTH_STENCIL_ATTACHMENT）----
    if (m_UseDepth) {
        VkImageCreateInfo depthInfo{};
        depthInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        depthInfo.imageType = VK_IMAGE_TYPE_2D;
        depthInfo.format = m_DepthFormat;
        depthInfo.extent = {static_cast<u32>(width), static_cast<u32>(height), 1};
        depthInfo.mipLevels = 1;
        depthInfo.arrayLayers = 1;
        depthInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        depthInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        depthInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                          (m_DepthSampleable ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u);
        depthInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        depthInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VmaAllocationCreateInfo depthAlloc{};
        depthAlloc.usage = VMA_MEMORY_USAGE_AUTO;
        depthAlloc.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        if (!GS_VK_CHECK(vmaCreateImage(allocator, &depthInfo, &depthAlloc, &m_DepthImage,
                                        &m_DepthAllocation, nullptr),
                         "vmaCreateImage(深度)")) {
            m_DepthImage = VK_NULL_HANDLE;
            m_DepthAllocation = VK_NULL_HANDLE;
            return false;
        }

        VkImageViewCreateInfo depthViewInfo{};
        depthViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        depthViewInfo.image = m_DepthImage;
        depthViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        depthViewInfo.format = m_DepthFormat;
        depthViewInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
        depthViewInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
        depthViewInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
        depthViewInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        depthViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        depthViewInfo.subresourceRange.baseMipLevel = 0;
        depthViewInfo.subresourceRange.levelCount = 1;
        depthViewInfo.subresourceRange.baseArrayLayer = 0;
        depthViewInfo.subresourceRange.layerCount = 1;
        if (!GS_VK_CHECK(vkCreateImageView(device, &depthViewInfo, nullptr, &m_DepthImageView),
                         "vkCreateImageView(深度)")) {
            m_DepthImageView = VK_NULL_HANDLE;
            return false;
        }
    }

    // ---- framebuffer ----
    VkImageView framebufferViews[2] = {m_ImageView, m_DepthImageView};
    VkFramebufferCreateInfo framebufferInfo{};
    framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebufferInfo.renderPass = m_RenderPass;
    framebufferInfo.attachmentCount = m_UseDepth ? 2u : 1u;
    framebufferInfo.pAttachments = framebufferViews;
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
    VkImageView depthImageView = m_DepthImageView;
    VkImage depthImage = m_DepthImage;
    VmaAllocation depthAllocation = m_DepthAllocation;
    m_Framebuffer = VK_NULL_HANDLE;
    m_RenderPass = VK_NULL_HANDLE;
    m_ImageView = VK_NULL_HANDLE;
    m_Image = VK_NULL_HANDLE;
    m_Allocation = VK_NULL_HANDLE;
    m_DepthImageView = VK_NULL_HANDLE;
    m_DepthImage = VK_NULL_HANDLE;
    m_DepthAllocation = VK_NULL_HANDLE;
    m_Width = 0;
    m_Height = 0;

    if (framebuffer == VK_NULL_HANDLE && renderPass == VK_NULL_HANDLE &&
        imageView == VK_NULL_HANDLE && image == VK_NULL_HANDLE && depthImageView == VK_NULL_HANDLE &&
        depthImage == VK_NULL_HANDLE) {
        return;
    }
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        // 设备已经销毁：这些句柄随它一起消失了，不需要（也不能）再销毁。
        return;
    }

    // 只捕获句柄与上下文指针，不捕获 this：延迟回调可能在本对象析构之后才执行。
    const VkDevice device = m_Context->Device();
    const VmaAllocator allocator = m_Context->Allocator();
    m_Context->DeferDestroy([device, allocator, framebuffer, renderPass, imageView, depthImageView,
                             image, allocation, depthImage, depthAllocation]() {
        // 依赖顺序：framebuffer 引用 pass + 两个 view，view 引用各自的 image。
        if (framebuffer != VK_NULL_HANDLE) {
            vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
        if (renderPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, renderPass, nullptr);
        }
        if (imageView != VK_NULL_HANDLE) {
            vkDestroyImageView(device, imageView, nullptr);
        }
        if (depthImageView != VK_NULL_HANDLE) {
            vkDestroyImageView(device, depthImageView, nullptr);
        }
        if (image != VK_NULL_HANDLE) {
            vmaDestroyImage(allocator, image, allocation);
        }
        if (depthImage != VK_NULL_HANDLE) {
            vmaDestroyImage(allocator, depthImage, depthAllocation);
        }
    });
}

bool VKFramebuffer::ReadPixels(std::vector<u8>& out) const {
    if (!IsValid() || m_Width <= 0 || m_Height <= 0) {
        return false;
    }
    if (m_ColorFormat != TextureFormat::RGBA8) {
        GS_LOG_ERROR("Vulkan: VKFramebuffer::ReadPixels 仅支持 RGBA8 颜色附件");
        return false;
    }
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE ||
        m_Context->Allocator() == VK_NULL_HANDLE) {
        return false;
    }
    const VmaAllocator allocator = m_Context->Allocator();
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(m_Width) *
                               static_cast<VkDeviceSize>(m_Height) * 4u;

    // host-visible staging buffer（回读目的地；VK_MEMORY 随机访问 + 常驻映射）。
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = bytes;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
                      VMA_ALLOCATION_CREATE_MAPPED_BIT;

    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation stagingAllocation = VK_NULL_HANDLE;
    VmaAllocationInfo stagingInfo{};
    if (!GS_VK_CHECK(vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &staging,
                                     &stagingAllocation, &stagingInfo),
                     "vmaCreateBuffer(readback)")) {
        return false;
    }
    if (stagingInfo.pMappedData == nullptr) {
        GS_LOG_ERROR("Vulkan: 回读 staging 缓冲映射失败（pMappedData 为空）");
        vmaDestroyBuffer(allocator, staging, stagingAllocation);
        return false;
    }

    // 上一次 render pass 结束时的布局：sampleable=true → SHADER_READ_ONLY，否则 TRANSFER_SRC。
    const VkImageLayout baseLayout = m_Sampleable ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                  : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkImage image = m_Image;
    const bool copied = m_Context->ImmediateSubmit([&](VkCommandBuffer cmd) -> bool {
        const auto barrier = [cmd, image](VkImageLayout oldL, VkImageLayout newL,
                                          VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
                                          VkPipelineStageFlags dstStage, VkAccessFlags dstAccess) {
            VkImageMemoryBarrier b{};
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.srcAccessMask = srcAccess;
            b.dstAccessMask = dstAccess;
            b.oldLayout = oldL;
            b.newLayout = newL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = image;
            b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            b.subresourceRange.baseMipLevel = 0;
            b.subresourceRange.levelCount = 1;
            b.subresourceRange.baseArrayLayer = 0;
            b.subresourceRange.layerCount = 1;
            vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
        };

        // ① 渲染写入 → TRANSFER_SRC（可作拷贝源）。
        barrier(baseLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);

        // ② 整图 → staging（行优先紧凑排布，与 GL 的自顶向下行序一致）。
        VkBufferImageCopy region{};
        region.bufferOffset = 0;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = 0;
        region.imageSubresource.baseArrayLayer = 0;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = {0, 0, 0};
        region.imageExtent = {static_cast<u32>(m_Width), static_cast<u32>(m_Height), 1};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1,
                               &region);

        // ③ 恢复原布局（下一帧 render pass 的 initialLayout=UNDEFINED 本就不看旧布局，
        //    但保持状态干净便于 validation 与后续采样/呈现路径复用）。
        if (m_Sampleable) {
            barrier(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, baseLayout,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        } else {
            barrier(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, baseLayout,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
        }
        return true;
    });

    bool ok = false;
    if (copied) {
        if (vmaInvalidateAllocation(allocator, stagingAllocation, 0, bytes) == VK_SUCCESS) {
            out.resize(static_cast<std::size_t>(bytes));
            std::memcpy(out.data(), stagingInfo.pMappedData, static_cast<std::size_t>(bytes));
            ok = true;
        } else {
            GS_LOG_ERROR("Vulkan: 回读 staging 缓冲 invalidate 失败");
        }
    }
    // ImmediateSubmit 已在 fence 上等完，此缓冲不再有 GPU 使用，可立即销毁。
    vmaDestroyBuffer(allocator, staging, stagingAllocation);
    return ok;
}

} // namespace vk
} // namespace gs
