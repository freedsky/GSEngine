#pragma once

// Vulkan 后端内部公共头。
// 只允许 render/backend/vk/ 下的文件 include；其他后端、render 公共接口、上层都不得 include。
// volk（动态加载函数指针）与 VMA（显存分配）只在这里集中引入，其他 vk/*.cpp 通过它拿类型。

#include <volk.h>
#include <vma/vk_mem_alloc.h>

#include <functional>
#include <memory>
#include <vector>

#include "core/Types.h"

namespace gs {

class IWindow;

namespace vk {

class VKSwapchain;

// 帧槽数（CPU 最多领先 GPU 的帧数）：每槽一套命令池/命令缓冲/fence/信号量。
inline constexpr u32 kFramesInFlight = 2;

// 日志用可读名字；未知值返回 "VK_xxx_UNKNOWN" 风格的占位串，不返回空指针。
[[nodiscard]] const char* ResultName(VkResult result) noexcept;
[[nodiscard]] const char* PresentModeName(VkPresentModeKHR mode) noexcept;
[[nodiscard]] const char* FormatName(VkFormat format) noexcept;
[[nodiscard]] const char* DeviceTypeName(VkPhysicalDeviceType type) noexcept;

// 关键路径（初始化、交换链创建/重建、提交）的 VkResult 检查：
// 非 VK_SUCCESS 时写一条带操作名与结果名的 ERROR 日志并返回 false；不抛异常。
[[nodiscard]] bool Check(VkResult result, const char* what) noexcept;

// 用法：if (!GS_VK_CHECK(vkCreateXxx(...), "vkCreateXxx")) { ... }
#define GS_VK_CHECK(expr, what) ::gs::vk::Check((expr), (what))

// Vulkan 上下文：持有从 VkInstance 到 VkDevice / VMA 的全部"设备级单例"，
// 外加交换链、每帧槽同步对象与延迟删除队列。
//
// 生命周期由 VKBackend 拥有（unique_ptr）；所有 VK* 资源类只借指针，不各自建设备，
// 保证"单设备"模型与 OpenGL 后端一致。
//
// Init 顺序（任意一步失败都会清理已建部分并返回 false，原因写日志）：
//   volkInitialize → VkInstance（Debug 下尝试 validation + debug messenger）
//   → surface（IWindow::CreateVulkanSurface）→ 选物理设备 → VkDevice + 队列
//   → VMA → 交换链 → 每帧槽（命令池 / 命令缓冲 / fence / 信号量）
class VKContext {
public:
    // 构造函数也必须放在 .cpp：成员 unique_ptr<VKSwapchain> 在头文件里是不完整类型，
    // 内联的默认构造/析构会在析构路径实例化 delete 不完整类型而编译失败。
    VKContext();
    ~VKContext();

    VKContext(const VKContext&) = delete;
    VKContext& operator=(const VKContext&) = delete;

    // 绑定窗口并建立 instance / device / swapchain。失败返回 false（已写日志）。
    [[nodiscard]] bool Init(IWindow& window);
    // 按依赖逆序销毁全部对象（可重复调用）。会等 GPU 空闲并清空延迟删除队列。
    void Shutdown();

    [[nodiscard]] bool IsValid() const noexcept { return m_Device != VK_NULL_HANDLE; }

    // ---- 句柄访问 ----
    [[nodiscard]] VkInstance Instance() const noexcept { return m_Instance; }
    [[nodiscard]] VkPhysicalDevice PhysicalDevice() const noexcept { return m_PhysicalDevice; }
    [[nodiscard]] VkDevice Device() const noexcept { return m_Device; }
    [[nodiscard]] VkQueue GraphicsQueue() const noexcept { return m_GraphicsQueue; }
    [[nodiscard]] VkQueue PresentQueue() const noexcept { return m_PresentQueue; }
    [[nodiscard]] u32 GraphicsFamily() const noexcept { return m_GraphicsFamily; }
    [[nodiscard]] u32 PresentFamily() const noexcept { return m_PresentFamily; }
    [[nodiscard]] VmaAllocator Allocator() const noexcept { return m_Allocator; }
    [[nodiscard]] VKSwapchain* Swapchain() const noexcept { return m_Swapchain.get(); }
    // 交换链代数：每次成功创建/重建 +1。VKDevice 用它判断缓存的默认 render pass 是否过期。
    [[nodiscard]] u32 SwapchainGeneration() const noexcept { return m_SwapchainGeneration; }
    [[nodiscard]] const VkPhysicalDeviceProperties& DeviceProperties() const noexcept {
        return m_DeviceProperties;
    }
    // 交换链最近一次呈现/获取报告了 OUT_OF_DATE / SUBOPTIMAL，或需要重建。
    [[nodiscard]] bool SwapchainOutOfDate() const noexcept { return m_SwapchainOutOfDate; }

    // ---- 帧槽（命令录制）----
    // 等当前帧槽上一轮的 GPU 工作完成（fence），并执行绑在该槽上的延迟删除。
    // 不重置 fence：真正重置发生在 SubmitAndPresent 里提交之前——
    // 这样 acquire 失败跳帧时 fence 仍然是 signaled，下一帧不会死等。
    [[nodiscard]] bool WaitFrameSlot();

    // 重置命令池并开始录制当前帧命令缓冲（不碰 fence）。
    [[nodiscard]] bool BeginRecording();

    // 结束命令缓冲 → 提交（等 imageAvailable，signal 每图 renderFinished 与该槽 fence）→ 呈现。
    // 推进帧槽；呈现返回 OUT_OF_DATE / SUBOPTIMAL 时只标脏，由 VKDevice 下一帧重建。
    [[nodiscard]] bool SubmitAndPresent(u32 imageIndex);

    // 当前帧槽命令缓冲；不在录制期间为 VK_NULL_HANDLE。
    [[nodiscard]] VkCommandBuffer CommandBuffer() const noexcept;
    // 当前帧槽的"图像可用"信号量（供 vkAcquireNextImageKHR 使用）。
    [[nodiscard]] VkSemaphore ImageAvailableSemaphore() const noexcept;
    [[nodiscard]] bool IsRecording() const noexcept { return m_Recording; }
    // 当前正在录制 / 下一次提交使用的帧槽（0..kFramesInFlight-1）。
    // 动态顶点缓冲按槽各持一份映射内存，写入时用它选槽。
    [[nodiscard]] u32 FrameSlotIndex() const noexcept { return m_FrameSlot; }

    // 成功开始录制的帧序号（每次 BeginRecording 成功后 +1）。
    // 同一帧内可能有多批绘制（主场景一批、HUD 一批），动态顶点缓冲按帧序号
    // 分配批次的追加游标：换帧后槽的上一轮 GPU 工作已在 WaitFrameSlot 等完，游标归零安全。
    [[nodiscard]] u32 FrameSerial() const noexcept { return m_FrameSerial; }

    // ---- 纹理描述符（M5）----
    // 全后端共用的 set 0 / binding 0 COMBINED_IMAGE_SAMPLER 布局：
    // 着色器的管线布局与每张纹理的描述符集都基于同一个对象，避免布局兼容性歧义。
    [[nodiscard]] VkDescriptorSetLayout TextureSetLayout() const noexcept {
        return m_TextureSetLayout;
    }
    // 从描述符池分配一个纹理描述符集；失败返回 VK_NULL_HANDLE 并写错误日志。
    [[nodiscard]] VkDescriptorSet AllocateTextureDescriptorSet();

    // ---- 光照/材质 UBO 描述符（M15.0，set 1）----
    // set 1 / binding 0：UNIFORM_BUFFER（顶点 + 片段阶段可读）。
    [[nodiscard]] VkDescriptorSetLayout UniformSetLayout() const noexcept {
        return m_UniformSetLayout;
    }
    [[nodiscard]] VkDescriptorSet AllocateUniformDescriptorSet();
    void FreeUniformDescriptorSet(VkDescriptorSet set);

    // ---- 阴影采样器描述符（M15.3，set 2）----
    // set 2 / binding 0：级联阴影图（4 层 compare），binding 1：聚光阴影图集（8 层 compare）。
    // 仅 Mesh / MeshInstanced 管线的片段阶段使用；GL 侧对应 sampler2DArrayShadow。
    [[nodiscard]] VkDescriptorSetLayout ShadowSetLayout() const noexcept {
        return m_ShadowSetLayout;
    }
    [[nodiscard]] VkDescriptorSet AllocateShadowDescriptorSet();

    // ---- 后处理链采样器描述符（M15.5，set 0）----
    // set 0 / binding 0 + binding 1：两个 COMBINED_IMAGE_SAMPLER（片段阶段）。
    // 与纹理集用的单绑定 TextureSetLayout 不同（后处理全屏 pass 需要「当前源 + 第二输入」），
    // 后处理管线布局只挂这一个 set。描述符池由 VKRenderer3D 按目标批次自建/延迟销毁。
    [[nodiscard]] VkDescriptorSetLayout PostSetLayout() const noexcept {
        return m_PostSetLayout;
    }

    // ---- 一次性上传（M5）----
    // 用专用命令池录制并提交一段一次性工作（纹理 staging 拷贝 / mipmap 生成 / 静态缓冲上传），
    // 提交后等待专用 fence 完成。成功返回 true；record 返回 false 或任一 Vulkan 调用失败返回 false。
    // 可在帧间资源加载阶段调用，也可在帧录制期间（命令缓冲尚未提交）调用，单线程模型下安全。
    [[nodiscard]] bool ImmediateSubmit(const std::function<bool(VkCommandBuffer)>& record);

    // 等设备空闲（vkDeviceWaitIdle）；失败写错误日志。
    [[nodiscard]] bool WaitIdle();

    // 延迟删除：把销毁动作推迟到"引用它的 GPU 工作确定完成"之后。
    //   - 录制帧期间调用 → 绑到当前帧槽：等该槽下一次 fence 时执行（同队列提交按序完成，
    //     届时的 fence 覆盖本帧及之前所有帧）；
    //   - 帧间调用 → 绑到最近一次提交的帧槽（该槽 fence 覆盖了最近提交的那一帧）；
    //   - 未初始化或从未提交过 → 立即执行（此时 GPU 必然空闲）。
    // 所有 GPU 资源析构都必须走这里，否则会出现"GPU 还在用已销毁 handle"的崩溃/校验错误。
    void DeferDestroy(std::function<void()> destroy);

    // 重建交换链（保留 surface）：vkDeviceWaitIdle → 重建 → 代数 +1。
    // 调用方保证窗口尺寸非空。
    [[nodiscard]] bool RecreateSwapchain(bool vsync);

private:
    struct FrameSlot {
        VkCommandPool commandPool = VK_NULL_HANDLE;
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        VkFence inFlightFence = VK_NULL_HANDLE;
        VkSemaphore imageAvailable = VK_NULL_HANDLE;
        std::vector<std::function<void()>> deferred;
    };

    [[nodiscard]] bool CreateInstance();
    // 用窗口创建 surface；失败返回 VK_NULL_HANDLE。成功后所有权交给 VKSwapchain（它负责销毁）。
    [[nodiscard]] VkSurfaceKHR CreateSurface();
    [[nodiscard]] bool PickPhysicalDevice(VkSurfaceKHR surface);
    [[nodiscard]] bool CreateDevice();
    [[nodiscard]] bool CreateAllocator();
    [[nodiscard]] bool CreateDescriptors();
    [[nodiscard]] bool CreateImmediate();
    [[nodiscard]] bool CreateFrameSlots();
    void DestroyFrameSlots();
    void DestroyImmediate();
    void DestroyDescriptors();
    // 在设备空闲（或即将销毁设备）时执行全部槽里的延迟删除。
    void FlushAllDeferred();

    // 校验层调试回调：Error → ERROR 日志，Warn → WARN 日志，其余 → TRACE。
    static VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT type,
        const VkDebugUtilsMessengerCallbackDataEXT* data, void* userData);

    IWindow* m_Window = nullptr;

    VkInstance m_Instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_DebugMessenger = VK_NULL_HANDLE;
    bool m_ValidationEnabled = false;

    VkPhysicalDevice m_PhysicalDevice = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties m_DeviceProperties{};
    u32 m_GraphicsFamily = 0;
    u32 m_PresentFamily = 0;
    VkDevice m_Device = VK_NULL_HANDLE;
    VkQueue m_GraphicsQueue = VK_NULL_HANDLE;
    VkQueue m_PresentQueue = VK_NULL_HANDLE;
    VmaAllocator m_Allocator = VK_NULL_HANDLE;

    std::unique_ptr<VKSwapchain> m_Swapchain;
    u32 m_SwapchainGeneration = 0;
    bool m_SwapchainOutOfDate = false;

    // 纹理描述符布局 + 池（M5）：池容量覆盖 2D 引擎纹理数量，一次性分配不单独释放。
    VkDescriptorSetLayout m_TextureSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_DescriptorPool = VK_NULL_HANDLE;
    // set 1：UBO 描述符布局与池（独立池 + FREE 位，UBO 销毁时可单独归还描述符集）。
    VkDescriptorSetLayout m_UniformSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_UniformDescriptorPool = VK_NULL_HANDLE;
    // set 2：阴影采样器描述符布局与池（固定几张：每渲染器 1 张 compare 集 + 调试用普通集）。
    VkDescriptorSetLayout m_ShadowSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_ShadowDescriptorPool = VK_NULL_HANDLE;
    // M15.5：后处理 set 0 布局（binding 0/1 采样器；池由 VKRenderer3D 私有管理）。
    VkDescriptorSetLayout m_PostSetLayout = VK_NULL_HANDLE;

    // 一次性上传（M5）：专用命令池 / 命令缓冲 / fence。
    VkCommandPool m_ImmediatePool = VK_NULL_HANDLE;
    VkCommandBuffer m_ImmediateBuffer = VK_NULL_HANDLE;
    VkFence m_ImmediateFence = VK_NULL_HANDLE;

    FrameSlot m_Slots[kFramesInFlight]{};
    u32 m_FrameSlot = 0;           // 当前正在录制 / 即将录制的帧槽
    u32 m_FrameSerial = 0;         // 已成功开始录制的帧计数（渲染器据此重置帧内追加游标）
    u32 m_LastSubmittedSlot = 0;   // 最近一次成功提交的帧槽（帧间延迟删除绑到它）
    bool m_HasSubmitted = false;
    bool m_Recording = false;
};

} // namespace vk
} // namespace gs
