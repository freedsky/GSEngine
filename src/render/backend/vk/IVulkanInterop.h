#pragma once

// Vulkan 互操作（可选接口，P2/编辑器用）：让上层（编辑器 ImGui Vulkan 后端）在不依赖
// Vulkan 头/内部类型的前提下，拿到渲染所需的原生句柄与“默认交换链 pass”控制。
//
// 约定：只有 Vulkan 后端实现本接口；OpenGL 后端不实现（上层 dynamic_cast 返回 nullptr 即走 GL 路径）。
// 全部句柄用 void* 暴露，避免把 volk/vulkan 头泄漏到编辑器层。

namespace gs {

class ITexture;

class IVulkanInterop {
public:
    virtual ~IVulkanInterop() = default;

    // 初始化期一次性查询（ImGui VK 后端 Init 需要）。
    struct InitInfo {
        void* instance = nullptr;          // VkInstance
        void* physicalDevice = nullptr;    // VkPhysicalDevice
        void* device = nullptr;            // VkDevice
        unsigned graphicsQueueFamily = 0;  // 队列族索引
        void* graphicsQueue = nullptr;     // VkQueue
        unsigned minImageCount = 2;        // >= 交换链图像数
        unsigned imageCount = 2;           // 交换链图像数
        void* defaultRenderPass = nullptr; // VkRenderPass（与交换链格式兼容的默认 pass）
    };
    [[nodiscard]] virtual bool QueryInitInfo(InitInfo& out) = 0;

    // 交换链代数（每次创建/重建交换链 +1）：上层据此发现默认 render pass 已换新、
    // 需要重建依赖该 pass 的管线（ImGui 主管线）；句柄值可能复用，代数不会。
    [[nodiscard]] virtual unsigned long long SwapchainGeneration() const = 0;

    // 等 GPU 空闲（vkDeviceWaitIdle）。上层释放 ImGui 自持的 Vulkan 对象前调用，
    // 避免销毁仍在上一帧命令缓冲里引用的缓冲/描述符/管线。
    [[nodiscard]] virtual bool WaitIdle() = 0;

    // 当前帧正在录制的命令缓冲（VkCommandBuffer；不在帧内返回 nullptr）。
    [[nodiscard]] virtual void* FrameCommandBuffer() = 0;

    // 确保当前帧有一个可录制绘制的 render pass（无则惰性开启交换链默认 CLEAR pass），
    // 返回当前 VkRenderPass；不在帧内/失败返回 nullptr。
    [[nodiscard]] virtual void* EnsureDrawPass() = 0;

    // 取得某纹理用于 ImGui 采样所需的原生信息（VkImageView + VkImageLayout 整型值）。
    // 成功返回 true；imageView 非空。不支持的类型返回 false。
    [[nodiscard]] virtual bool GetTexturePreview(const ITexture* texture, void** imageView,
                                                 int* layout) = 0;
};

} // namespace gs
