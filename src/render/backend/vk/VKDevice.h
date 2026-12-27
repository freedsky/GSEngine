#pragma once

// IDevice 的 Vulkan 实现：帧边界、清屏、视口与交换链重建编排。
//
// 只属于 render/backend/vk/。本头文件只被 VKBackend.cpp 与 VKCommon.cpp 引用，
// Vulkan 类型随 VKCommon.h 一起出现，不会泄漏到 render 公共接口或别的后端。

#include <functional>

#include "render/Device.h"
#include "render/backend/vk/VKCommon.h"

namespace gs {

class IWindow;

namespace vk {

// 帧流程（与 IDevice 注释中的约定一致）：
//   BeginFrame：必要且过期时重建交换链 → 等当前帧槽上一轮 GPU 完成 → acquire 图像
//               → 开始录制命令缓冲（此时**不**开启 render pass，留给第一次 Clear 惰性开启）
//   Clear     ：无 pass 时开启"交换链默认 render pass"（loadOp=CLEAR，finalLayout=PRESENT_SRC_KHR）；
//               已在 pass 内则 vkCmdClearAttachments
//   EndFrame  ：若本帧还没开过任何 pass，补开一个只有 CLEAR 的默认 pass（保证图像布局合法）；
//               结束 pass → 结束命令缓冲 → 提交 → 呈现（不在这里等 fence）
//
// M4 起存在两条渲染路径：
//   - 直接渲染到窗口：无 FBO 时由第一次 Clear 惰性开启交换链默认 pass（finalLayout=PRESENT_SRC）；
//   - 虚拟分辨率：VKFramebuffer::Bind → 离屏 pass → Unbind → VKPresenter 对交换链图像清黑 + blit
//     （此路径不开渲染通道，由 Presenter 直接做图像 barrier 并把交换链转到 PRESENT_SRC）。
class VKDevice final : public IDevice {
public:
    explicit VKDevice(VKContext& context);
    ~VKDevice() override;

    VKDevice(const VKDevice&) = delete;
    VKDevice& operator=(const VKDevice&) = delete;

    [[nodiscard]] bool Init(IWindow& window) override;
    void Shutdown() override;

    void BeginFrame() override;
    void EndFrame() override;

    void SetClearColor(const Color& color) override;
    void Clear() override;

    void SetViewport(Extent2D size) override;
    void OnResize(Extent2D size) override;

    // ---- M4：离屏渲染通道与呈现（VKFramebuffer / VKPresenter 内部使用，不属于公共接口）----
    [[nodiscard]] const Color& ClearColor() const noexcept { return m_ClearColor; }
    [[nodiscard]] bool InFrame() const noexcept { return m_InFrame; }
    // 当前帧正在录制的命令缓冲；不在帧内/未在录制时返回 VK_NULL_HANDLE。
    [[nodiscard]] VkCommandBuffer FrameCommandBuffer() const noexcept {
        return m_Context != nullptr ? m_Context->CommandBuffer() : VK_NULL_HANDLE;
    }
    [[nodiscard]] u32 CurrentImageIndex() const noexcept { return m_ImageIndex; }

    // 取（按需创建）交换链默认 render pass 的句柄，供 ImGui VK 后端 Init 使用；
    // 同时可带出该 pass 的颜色格式。失败返回 VK_NULL_HANDLE。
    [[nodiscard]] VkRenderPass GetOrCreateDefaultRenderPass(VkFormat* formatOut = nullptr);

    // 在当前帧命令缓冲上开启离屏 render pass（loadOp=CLEAR，clearValues 由 FBO 给出：
    // 第 1 项是颜色清屏值，带深度的 FBO 第 2 项是 depthStencil.depth），
    // 并把设备视口设为 FBO 尺寸（对应 GLFramebuffer::Bind 里的 glViewport(0,0,w,h)）。
    // format 是该 pass 颜色附件的格式：M5 起 VKRenderer2D 需要按"当前 pass + 格式"缓存管线。
    // hasDepth 表示该 pass 带深度附件（3D 管线需要；默认 pass 始终为 false）。
    [[nodiscard]] bool BeginOffscreenPass(VkRenderPass pass, VkFormat format,
                                          VkFramebuffer framebuffer, VkExtent2D extent,
                                          const VkClearValue* clearValues, u32 clearValueCount,
                                          bool hasDepth);
    // 确保当前有一个可以录制绘制的 render pass：已开着（离屏或默认）直接返回；
    // 都没开时惰性开启交换链默认 pass（loadOp=CLEAR，清屏色 = 设备当前 m_ClearColor）。
    // 返回当前 pass 句柄与（可选）其颜色格式；失败返回 VK_NULL_HANDLE。
    [[nodiscard]] VkRenderPass EnsureDrawPass(VkFormat* formatOut = nullptr);
    [[nodiscard]] VkRenderPass CurrentPass() const noexcept {
        return m_PassOpen ? m_ActivePass : VK_NULL_HANDLE;
    }
    [[nodiscard]] VkFormat CurrentPassFormat() const noexcept { return m_PassFormat; }
    // 当前打开 pass 的 renderArea 尺寸（M15.5 后处理链据此建 HDR 目标；未开 pass 时为 {0,0}）。
    [[nodiscard]] VkExtent2D CurrentPassExtent() const noexcept { return m_PassExtent; }
    // 当前开着的 pass 是否带深度附件（3D 渲染器据此拒绝在无深度目标上开启深度测试）。
    [[nodiscard]] bool CurrentPassHasDepth() const noexcept {
        return m_PassOpen && m_PassHasDepth;
    }
    // 在当前 pass 内把深度附件清到 depth（通常 1.0）：vkCmdClearAttachments，
    // 范围是当前 pass 的 renderArea。要求当前 pass 带深度附件，否则无操作。
    void ClearDepthAttachment(float depth = 1.0f);
    // 结束 Unbind 打开的离屏 pass；若当前开着的是默认 pass 则不归 Unbind 管（保持不动）。
    void EndOffscreenPass();
    // 暂挂当前打开的 pass（结束录制并记住重开参数），供阴影深度通道等次级 pass 插入；
    // 次级 pass 全部结束后调用 ResumeSuspendedPass 按原参数重开（loadOp=CLEAR 重新清屏）。
    void SuspendActivePass();
    [[nodiscard]] bool ResumeSuspendedPass();
    [[nodiscard]] bool HasSuspendedPass() const noexcept { return m_Suspended.valid; }
    // 结束任何还开着的 pass（Presenter 的防御性兜底：Vulkan 的 pass 不能并存/嵌套）。
    void EndActivePass();
    // Presenter 已经把结果直接写进交换链图像（清黑 + blit + 布局转 PRESENT_SRC）：
    // 标记本帧已有交换链写入，EndFrame 不再补默认清屏 pass，否则会把呈现结果盖掉。
    void MarkSwapchainWritten() noexcept { m_FrameHadRenderPass = true; }
    // M15.6：帧录制开始（命令缓冲已开始录制、尚未开启任何 render pass）时回调。
    // 供渲染器录制必须在 render pass 之外执行的命令（时间戳查询池重置）；传空清除。
    void SetFrameBeginRecorder(std::function<void(VkCommandBuffer)> recorder) {
        m_FrameBeginRecorder = std::move(recorder);
    }

private:
    // 确保默认 render pass 与每个交换链图像的 framebuffer 存在且对应当前交换链（按 SwapchainGeneration 判断）。
    [[nodiscard]] bool EnsureDefaultPass();
    void DestroyDefaultPass();
    // 以 clearValue 开启默认 render pass（loadOp=CLEAR），并设置动态 viewport/scissor。
    [[nodiscard]] bool BeginDefaultPass(const VkClearValue& clearValue);
    void ApplyViewportAndScissor(VkExtent2D passExtent);
    [[nodiscard]] bool RecreateSwapchain();

    VKContext* m_Context = nullptr;
    IWindow* m_Window = nullptr;

    Color m_ClearColor = Color::Black();
    Extent2D m_Viewport{};

    bool m_Initialized = false;
    bool m_InFrame = false;          // BeginFrame 成功且尚未 EndFrame
    std::function<void(VkCommandBuffer)> m_FrameBeginRecorder; // M15.6 帧起步回调（可为空）
    bool m_SwapchainDirty = false;   // OnResize 或 acquire/present 报告 SUBOPTIMAL

    u32 m_ImageIndex = 0;            // 本帧 acquire 到的交换链图像
    bool m_PassOpen = false;         // 当前命令缓冲里是否有未结束的 render pass
    bool m_PassIsDefault = false;    // 该 pass 是否是交换链默认 pass
    bool m_FrameHadRenderPass = false;
    VkExtent2D m_PassExtent{};
    // 当前开着的 pass 句柄、颜色格式与是否有深度附件（供渲染器按兼容的 pass 创建/复用管线）。
    VkRenderPass m_ActivePass = VK_NULL_HANDLE;
    VkFormat m_PassFormat = VK_FORMAT_UNDEFINED;
    bool m_PassHasDepth = false;

    // 暂挂 pass 的重开参数（M15.3：阴影深度预通道插在主 pass 之前）。
    VkFramebuffer m_PassFramebuffer = VK_NULL_HANDLE;
    VkClearValue m_PassClearValues[2]{};
    u32 m_PassClearCount = 0;
    struct SuspendedPass {
        bool valid = false;
        bool isDefault = false;
        VkRenderPass pass = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{};
        bool hasDepth = false;
        u32 clearCount = 0;
        VkClearValue clearValues[2]{};
        Extent2D viewport{};
    } m_Suspended{};

    // 默认 render pass / framebuffer 随交换链格式与图像数量缓存，交换链重建后按需重建。
    VkRenderPass m_DefaultPass = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> m_DefaultFramebuffers;
    u32 m_PassGeneration = 0;
};

} // namespace vk
} // namespace gs
