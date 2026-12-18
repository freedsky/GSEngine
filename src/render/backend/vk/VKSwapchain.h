#pragma once

// Vulkan 交换链封装：surface、swapchain、图像视图、格式/尺寸/呈现模式，
// 以及每张交换链图像独立的"渲染完成"信号量。
//
// 只在 render/backend/vk/ 内部使用；不暴露到 render 公共接口。
// 创建/重建/销毁都必须由 VKContext 编排（它负责 vkDeviceWaitIdle 与 SwapchainGeneration）。

#include "render/backend/vk/VKCommon.h"

namespace gs {

class IWindow;

namespace vk {

class VKSwapchain {
public:
    VKSwapchain() = default;
    ~VKSwapchain();

    VKSwapchain(const VKSwapchain&) = delete;
    VKSwapchain& operator=(const VKSwapchain&) = delete;

    // 首次创建：接管 surface（由 VKContext 用窗口创建），再建 swapchain 与全部附属对象。
    // 失败时自行清理（含销毁 surface）并返回 false，原因已写日志。
    [[nodiscard]] bool Create(VKContext& context, IWindow& window, VkSurfaceKHR surface, bool vsync);

    // 重建：保留 surface，销毁旧的视图 / 信号量 / swapchain 后按当前窗口尺寸新建。
    // 调用方（VKContext::RecreateSwapchain）保证此刻 GPU 与呈现引擎已经空闲。
    [[nodiscard]] bool Recreate(Extent2D windowSize, bool vsync);

    // 彻底销毁（含 surface：必须先于窗口销毁与 VkInstance 销毁）。可重复调用。
    void Destroy();

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] VkSurfaceKHR Surface() const noexcept { return m_Surface; }
    [[nodiscard]] VkSwapchainKHR Handle() const noexcept { return m_Swapchain; }
    [[nodiscard]] VkFormat Format() const noexcept { return m_Format; }
    [[nodiscard]] VkExtent2D Extent() const noexcept { return m_Extent; }
    [[nodiscard]] VkPresentModeKHR PresentMode() const noexcept { return m_PresentMode; }
    [[nodiscard]] u32 ImageCount() const noexcept { return static_cast<u32>(m_Images.size()); }

    // 越界返回 VK_NULL_HANDLE（调用方判空，不做断言崩溃）。
    [[nodiscard]] VkImage Image(u32 index) const noexcept;
    [[nodiscard]] VkImageView View(u32 index) const noexcept;
    [[nodiscard]] VkSemaphore RenderFinishedSemaphore(u32 imageIndex) const noexcept;

    // 窗口尺寸与创建时记录的不一致 → 需要重建。
    // （只比较记录值而不是每帧查 surface capabilities：真正"表面变了"的情况
    //   acquire/present 会返回 OUT_OF_DATE / SUBOPTIMAL，那条路径也会触发重建。）
    [[nodiscard]] bool IsOutOfDate(Extent2D windowSize) const noexcept;

    // 获取下一张可渲染图像；结果可能是 VK_SUCCESS / VK_SUBOPTIMAL_KHR / VK_ERROR_OUT_OF_DATE_KHR。
    [[nodiscard]] VkResult AcquireNextImage(VkSemaphore semaphore, u32* imageIndex) const;

private:
    [[nodiscard]] bool CreateSwapchain(Extent2D windowSize, bool vsync);
    [[nodiscard]] bool CreateImageViews();
    [[nodiscard]] bool CreateRenderFinishedSemaphores();
    // destroySurface=true 时连同 surface 一并销毁（仅当 VkInstance 仍有效、窗口仍存活）。
    void DestroySwapchainObjects(bool destroySurface);

    VKContext* m_Context = nullptr;
    IWindow* m_Window = nullptr;

    VkSurfaceKHR m_Surface = VK_NULL_HANDLE;
    VkSwapchainKHR m_Swapchain = VK_NULL_HANDLE;
    VkFormat m_Format = VK_FORMAT_UNDEFINED;
    VkExtent2D m_Extent{};
    VkPresentModeKHR m_PresentMode = VK_PRESENT_MODE_FIFO_KHR;
    Extent2D m_WindowExtent{};

    std::vector<VkImage> m_Images;
    std::vector<VkImageView> m_Views;
    // 每张交换链图像一个：同一信号量在未被 present 消费前不能再次被 submit signal。
    std::vector<VkSemaphore> m_RenderFinished;
};

} // namespace vk
} // namespace gs
