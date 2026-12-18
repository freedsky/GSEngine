#include "render/backend/vk/VKSwapchain.h"

#include "core/Log.h"
#include "platform/Window.h"

#include <algorithm>

namespace gs {
namespace vk {

VKSwapchain::~VKSwapchain() {
    Destroy();
}

bool VKSwapchain::Create(VKContext& context, IWindow& window, VkSurfaceKHR surface, bool vsync) {
    m_Context = &context;
    m_Window = &window;
    m_Surface = surface;   // 从这一刻起 surface 归本对象所有，失败路径里 Destroy 会负责释放

    if (!CreateSwapchain(window.Size(), vsync)) {
        Destroy();
        return false;
    }
    return true;
}

bool VKSwapchain::Recreate(Extent2D windowSize, bool vsync) {
    if (m_Context == nullptr || m_Surface == VK_NULL_HANDLE) {
        return false;
    }
    // 调用方已经 vkDeviceWaitIdle：旧 swapchain/视图/信号量不会被 GPU 或呈现引擎再用。
    DestroySwapchainObjects(false);
    if (!CreateSwapchain(windowSize, vsync)) {
        DestroySwapchainObjects(false);
        return false;
    }
    return true;
}

void VKSwapchain::Destroy() {
    DestroySwapchainObjects(true);
    m_Context = nullptr;
    m_Window = nullptr;
}

bool VKSwapchain::IsValid() const noexcept {
    return m_Context != nullptr && m_Surface != VK_NULL_HANDLE && m_Swapchain != VK_NULL_HANDLE &&
           !m_Views.empty();
}

VkImage VKSwapchain::Image(u32 index) const noexcept {
    return index < m_Images.size() ? m_Images[index] : VK_NULL_HANDLE;
}

VkImageView VKSwapchain::View(u32 index) const noexcept {
    return index < m_Views.size() ? m_Views[index] : VK_NULL_HANDLE;
}

VkSemaphore VKSwapchain::RenderFinishedSemaphore(u32 imageIndex) const noexcept {
    return imageIndex < m_RenderFinished.size() ? m_RenderFinished[imageIndex] : VK_NULL_HANDLE;
}

bool VKSwapchain::IsOutOfDate(Extent2D windowSize) const noexcept {
    if (m_Swapchain == VK_NULL_HANDLE) {
        return true;
    }
    return windowSize.width != m_WindowExtent.width || windowSize.height != m_WindowExtent.height;
}

VkResult VKSwapchain::AcquireNextImage(VkSemaphore semaphore, u32* imageIndex) const {
    if (m_Context == nullptr || m_Swapchain == VK_NULL_HANDLE || semaphore == VK_NULL_HANDLE ||
        imageIndex == nullptr) {
        return VK_ERROR_UNKNOWN;
    }
    // 超时取无限：FIFO 下所有图像都在呈现引擎手里时，acquire 本身就是帧率节流点。
    return vkAcquireNextImageKHR(m_Context->Device(), m_Swapchain, UINT64_MAX, semaphore,
                                 VK_NULL_HANDLE, imageIndex);
}

bool VKSwapchain::CreateSwapchain(Extent2D windowSize, bool vsync) {
    const VkPhysicalDevice physical = m_Context->PhysicalDevice();
    const VkDevice device = m_Context->Device();

    VkSurfaceCapabilitiesKHR caps{};
    if (!GS_VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, m_Surface, &caps),
                     "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")) {
        return false;
    }

    // ---- 表面格式：优先 8 位 BGRA/RGBA 的 UNORM（与 2D 管线的 R8G8B8A8 离屏目标 blit 兼容）----
    u32 formatCount = 0;
    if (!GS_VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, m_Surface, &formatCount, nullptr),
                     "vkGetPhysicalDeviceSurfaceFormatsKHR")) {
        return false;
    }
    if (formatCount == 0) {
        GS_LOG_ERROR("Vulkan: 表面不提供任何格式（surface formats 数量为 0）");
        return false;
    }
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    if (!GS_VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, m_Surface, &formatCount,
                                                          formats.data()),
                     "vkGetPhysicalDeviceSurfaceFormatsKHR")) {
        return false;
    }

    VkSurfaceFormatKHR chosen = formats[0];
    if (formats.size() == 1 && formats[0].format == VK_FORMAT_UNDEFINED) {
        // 旧式驱动：格式由应用决定，选最常见的 BGRA8 UNORM。
        chosen.format = VK_FORMAT_B8G8R8A8_UNORM;
        chosen.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    } else {
        constexpr VkFormat kPreferredFormats[] = {
            VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB,
            VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB,
        };
        bool found = false;
        for (VkFormat candidate : kPreferredFormats) {
            for (const VkSurfaceFormatKHR& format : formats) {
                if (format.format == candidate &&
                    format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                    chosen = format;
                    found = true;
                    break;
                }
            }
            if (found) {
                break;
            }
        }
        // 没匹配上就保留 formats[0]（保证能建出交换链，而不是直接失败）。
    }

    // ---- 呈现模式：vsync → FIFO（规范保证一定支持）；非 vsync → IMMEDIATE 优先，其次 MAILBOX，
    //      都没有就回落 FIFO（此时等于强制 vsync，日志里会如实打印实际选中的模式）。----
    u32 modeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical, m_Surface, &modeCount, nullptr);
    std::vector<VkPresentModeKHR> modes(modeCount);
    if (modeCount > 0) {
        vkGetPhysicalDeviceSurfacePresentModesKHR(physical, m_Surface, &modeCount, modes.data());
    }

    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync) {
        const auto hasMode = [&modes](VkPresentModeKHR mode) {
            for (VkPresentModeKHR candidate : modes) {
                if (candidate == mode) {
                    return true;
                }
            }
            return false;
        };
        if (hasMode(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
            presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        } else if (hasMode(VK_PRESENT_MODE_MAILBOX_KHR)) {
            presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        }
    }

    // ---- 尺寸：currentExtent 有效（非 0xFFFFFFFF）就听驱动的；否则夹到驱动允许的范围内 ----
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu || extent.height == 0xFFFFFFFFu) {
        const u32 requestedWidth = static_cast<u32>(windowSize.width > 0 ? windowSize.width : 1);
        const u32 requestedHeight = static_cast<u32>(windowSize.height > 0 ? windowSize.height : 1);
        extent.width = std::clamp(requestedWidth, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height =
            std::clamp(requestedHeight, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        GS_LOG_ERROR("Vulkan: 交换链尺寸为 0（窗口最小化？）");
        return false;
    }

    // 至少 2 张：1 张时 acquire 与 present 会互相卡死（没有"下一张"可画）。
    u32 imageCount = std::max(caps.minImageCount, 2u);
    if (caps.maxImageCount != 0 && imageCount > caps.maxImageCount) {
        imageCount = caps.maxImageCount;
    }

    // ---- compositeAlpha：优先 OPAQUE，否则取驱动支持的第一种 ----
    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0) {
        constexpr VkCompositeAlphaFlagBitsKHR kAlphaFlags[] = {
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        };
        for (VkCompositeAlphaFlagBitsKHR flag : kAlphaFlags) {
            if ((caps.supportedCompositeAlpha & flag) != 0) {
                compositeAlpha = flag;
                break;
            }
        }
    }

    VkSwapchainCreateInfoKHR createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    createInfo.surface = m_Surface;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = chosen.format;
    createInfo.imageColorSpace = chosen.colorSpace;
    createInfo.imageExtent = extent;
    createInfo.imageArrayLayers = 1;
    // COLOR_ATTACHMENT：直渲模式下默认 render pass 直接画在交换链图像上；
    // TRANSFER_DST：Presenter 清黑 + vkCmdBlitImage 的目标（虚拟分辨率模式）。
    createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (m_Context->GraphicsFamily() != m_Context->PresentFamily()) {
        const u32 families[] = {m_Context->GraphicsFamily(), m_Context->PresentFamily()};
        createInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        createInfo.queueFamilyIndexCount = 2;
        createInfo.pQueueFamilyIndices = families;
    } else {
        createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    createInfo.preTransform = caps.currentTransform;
    createInfo.compositeAlpha = compositeAlpha;
    createInfo.presentMode = presentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = VK_NULL_HANDLE;   // 重建前旧交换链已被销毁

    if (!GS_VK_CHECK(vkCreateSwapchainKHR(device, &createInfo, nullptr, &m_Swapchain),
                     "vkCreateSwapchainKHR")) {
        m_Swapchain = VK_NULL_HANDLE;
        return false;
    }

    m_Format = chosen.format;
    m_Extent = extent;
    m_PresentMode = presentMode;
    m_WindowExtent = windowSize;

    u32 actualCount = 0;
    if (!GS_VK_CHECK(vkGetSwapchainImagesKHR(device, m_Swapchain, &actualCount, nullptr),
                     "vkGetSwapchainImagesKHR") ||
        actualCount == 0) {
        GS_LOG_ERROR("Vulkan: 交换链图像数量为 0");
        return false;
    }
    m_Images.resize(actualCount);
    if (!GS_VK_CHECK(vkGetSwapchainImagesKHR(device, m_Swapchain, &actualCount, m_Images.data()),
                     "vkGetSwapchainImagesKHR")) {
        return false;
    }

    if (!CreateImageViews() || !CreateRenderFinishedSemaphores()) {
        return false;
    }
    return true;
}

bool VKSwapchain::CreateImageViews() {
    const VkDevice device = m_Context->Device();
    m_Views.reserve(m_Images.size());
    for (VkImage image : m_Images) {
        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = image;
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

        VkImageView view = VK_NULL_HANDLE;
        if (!GS_VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &view), "vkCreateImageView")) {
            return false;
        }
        m_Views.push_back(view);
    }
    return true;
}

bool VKSwapchain::CreateRenderFinishedSemaphores() {
    const VkDevice device = m_Context->Device();
    m_RenderFinished.reserve(m_Images.size());
    for (std::size_t i = 0; i < m_Images.size(); ++i) {
        VkSemaphoreCreateInfo semaphoreInfo{};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkSemaphore semaphore = VK_NULL_HANDLE;
        if (!GS_VK_CHECK(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &semaphore),
                         "vkCreateSemaphore(renderFinished)")) {
            return false;
        }
        m_RenderFinished.push_back(semaphore);
    }
    return true;
}

void VKSwapchain::DestroySwapchainObjects(bool destroySurface) {
    if (m_Context != nullptr) {
        const VkDevice device = m_Context->Device();
        if (device != VK_NULL_HANDLE) {
            for (VkSemaphore semaphore : m_RenderFinished) {
                if (semaphore != VK_NULL_HANDLE) {
                    vkDestroySemaphore(device, semaphore, nullptr);
                }
            }
            for (VkImageView view : m_Views) {
                if (view != VK_NULL_HANDLE) {
                    vkDestroyImageView(device, view, nullptr);
                }
            }
            if (m_Swapchain != VK_NULL_HANDLE) {
                vkDestroySwapchainKHR(device, m_Swapchain, nullptr);
                m_Swapchain = VK_NULL_HANDLE;
            }
        }
        m_RenderFinished.clear();
        m_Views.clear();
        m_Images.clear();

        if (destroySurface && m_Surface != VK_NULL_HANDLE) {
            if (m_Window != nullptr && m_Context->Instance() != VK_NULL_HANDLE) {
                m_Window->DestroyVulkanSurface(m_Context->Instance(),
                                               reinterpret_cast<void*>(m_Surface));
            }
            m_Surface = VK_NULL_HANDLE;
        }
    } else {
        m_RenderFinished.clear();
        m_Views.clear();
        m_Images.clear();
        if (destroySurface) {
            m_Surface = VK_NULL_HANDLE;
        }
    }

    m_Format = VK_FORMAT_UNDEFINED;
    m_Extent = VkExtent2D{0, 0};
    m_PresentMode = VK_PRESENT_MODE_FIFO_KHR;
    m_WindowExtent = Extent2D{};
}

} // namespace vk
} // namespace gs
