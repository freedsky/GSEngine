#include "render/backend/vk/VKDevice.h"

#include "core/Log.h"
#include "platform/Window.h"
#include "render/backend/vk/VKSwapchain.h"

#include <utility>

namespace gs {
namespace vk {

VKDevice::VKDevice(VKContext& context) : m_Context(&context) {}

VKDevice::~VKDevice() {
    Shutdown();
}

bool VKDevice::Init(IWindow& window) {
    if (m_Context == nullptr || !m_Context->IsValid()) {
        GS_LOG_ERROR("VKDevice::Init: Vulkan 上下文无效");
        return false;
    }

    m_Window = &window;
    m_Viewport = window.Size();
    m_ClearColor = Color::Black();
    m_InFrame = false;
    m_SwapchainDirty = false;
    m_PassOpen = false;
    m_PassIsDefault = false;
    m_FrameHadRenderPass = false;
    m_ActivePass = VK_NULL_HANDLE;
    m_PassFormat = VK_FORMAT_UNDEFINED;
    m_PassHasDepth = false;
    m_Initialized = true;
    return true;
}

void VKDevice::Shutdown() {
    if (m_Context != nullptr && m_Context->Device() != VK_NULL_HANDLE) {
        // 销毁默认 pass / framebuffer 之前必须等 GPU 空闲：最后一帧可能还在用它们。
        if (vkDeviceWaitIdle(m_Context->Device()) != VK_SUCCESS) {
            GS_LOG_WARN("Vulkan: VKDevice::Shutdown 时 vkDeviceWaitIdle 未返回成功");
        }
        DestroyDefaultPass();
    }

    m_DefaultFramebuffers.clear();
    m_DefaultPass = VK_NULL_HANDLE;
    m_PassGeneration = 0;
    m_PassOpen = false;
    m_PassIsDefault = false;
    m_FrameHadRenderPass = false;
    m_ActivePass = VK_NULL_HANDLE;
    m_PassFormat = VK_FORMAT_UNDEFINED;
    m_PassHasDepth = false;
    m_InFrame = false;
    m_SwapchainDirty = false;
    m_Initialized = false;
    m_Window = nullptr;
    m_Context = nullptr;
}

bool VKDevice::RecreateSwapchain() {
    if (m_Context == nullptr || m_Window == nullptr) {
        return false;
    }
    // 旧默认 pass / framebuffer 依附于旧交换链：不在这里销毁，EnsureDefaultPass 按代数变更重建。
    if (!m_Context->RecreateSwapchain(m_Window->VsyncEnabled())) {
        return false;
    }
    m_SwapchainDirty = false;
    return true;
}

void VKDevice::BeginFrame() {
    m_InFrame = false;
    if (!m_Initialized || m_Context == nullptr || !m_Context->IsValid() || m_Window == nullptr) {
        return;
    }

    // 最小化（尺寸 0）：整帧跳过——不 acquire、不提交、不 present，
    // 否则交换链会持续报 OUT_OF_DATE，日志被校验错误刷屏。
    if (m_Window->Size().IsEmpty()) {
        return;
    }

    VKSwapchain* swapchain = m_Context->Swapchain();
    if (swapchain == nullptr) {
        return;
    }

    // OnResize 只置脏；重建集中在帧首做（此刻上一帧的命令已提交完毕，可安全 waitIdle）。
    const bool needsRecreate = m_SwapchainDirty || m_Context->SwapchainOutOfDate() ||
                               swapchain->IsOutOfDate(m_Window->Size());
    if (needsRecreate) {
        if (!RecreateSwapchain()) {
            return;   // 跳帧；原因已写日志
        }
        swapchain = m_Context->Swapchain();
    }

    // ① 等当前帧槽上一轮 GPU 工作完成，并执行该槽上的延迟删除。
    //    注意这里不重置 fence：真正重置在提交前，acquire 失败跳帧时 fence 仍是 signaled。
    if (!m_Context->WaitFrameSlot()) {
        return;
    }

    // ② 取一张可渲染的交换链图像。
    u32 imageIndex = 0;
    VkResult acquire =
        swapchain->AcquireNextImage(m_Context->ImageAvailableSemaphore(), &imageIndex);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
        // 等待期间表面又变了：重建后重试一次。
        if (!RecreateSwapchain()) {
            return;
        }
        swapchain = m_Context->Swapchain();
        acquire = swapchain->AcquireNextImage(m_Context->ImageAvailableSemaphore(), &imageIndex);
    }
    if (acquire == VK_SUBOPTIMAL_KHR) {
        // 图像仍然能画：照常渲染这一帧，下一帧开头重建（不在这里重建，避免打断已开始的帧）。
        m_SwapchainDirty = true;
    } else if (acquire != VK_SUCCESS) {
        GS_LOG_ERROR("Vulkan: vkAcquireNextImageKHR 失败: {} ({}) —— 跳过本帧",
                     ResultName(acquire), static_cast<int>(acquire));
        return;
    }

    // ③ 重置命令池、开始录制本帧命令缓冲。render pass 不在这里开：
    //    Application 紧接着可能 Bind 离屏 FBO，惰性开启可以少一次无用的默认通道。
    if (!m_Context->BeginRecording()) {
        return;
    }

    m_ImageIndex = imageIndex;
    m_InFrame = true;
    m_PassOpen = false;
    m_PassIsDefault = false;
    m_ActivePass = VK_NULL_HANDLE;
    m_PassFormat = VK_FORMAT_UNDEFINED;
    m_PassHasDepth = false;
    m_FrameHadRenderPass = false;

    // M15.6：帧录制起步（尚未开任何 render pass）回调，供渲染器录制时间戳查询池重置等
    // 必须在 render pass 之外执行的命令。
    if (m_FrameBeginRecorder) {
        const VkCommandBuffer cmd = m_Context->CommandBuffer();
        if (cmd != VK_NULL_HANDLE) {
            m_FrameBeginRecorder(cmd);
        }
    }
}

void VKDevice::EndFrame() {
    if (m_Context == nullptr) {
        return;
    }
    if (!m_InFrame) {
        return;
    }

    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        m_InFrame = false;
        return;
    }

    if (!m_FrameHadRenderPass && !m_PassOpen) {
        // 本帧没有任何人开过 render pass（例如 M5 之前还没有可用的 Renderer2D）：
        // 仍然开一个只做 CLEAR 的默认 pass，保证交换链图像布局转到 PRESENT_SRC_KHR 且内容有定义。
        VkClearValue clearValue{};
        clearValue.color = {{m_ClearColor.r, m_ClearColor.g, m_ClearColor.b, m_ClearColor.a}};
        // 失败时只放弃这条兜底 pass（EnsureDefaultPass 已写错误日志），后面照常结束并提交。
        (void)BeginDefaultPass(clearValue);
    }
    if (m_PassOpen) {
        vkCmdEndRenderPass(cmd);
        m_PassOpen = false;
        m_PassIsDefault = false;
        m_ActivePass = VK_NULL_HANDLE;
        m_PassFormat = VK_FORMAT_UNDEFINED;
        m_PassHasDepth = false;
    }

    m_InFrame = false;
    m_FrameHadRenderPass = false;

    // 结束命令缓冲 → 提交（signal 该槽 fence 与该图像的 renderFinished）→ 呈现。
    // 不在这里等 fence：CPU 最多领先 GPU 一帧，下一轮帧首统一兜住。
    if (!m_Context->SubmitAndPresent(m_ImageIndex)) {
        GS_LOG_WARN("Vulkan: 本帧提交/呈现失败（原因见上方错误日志），下一帧继续尝试");
    }
}

void VKDevice::SetClearColor(const Color& color) {
    // 与 GL 语义一致：只记录，下一次 Clear 才生效。
    m_ClearColor = color;
}

void VKDevice::Clear() {
    if (!m_InFrame || m_Context == nullptr) {
        return;   // 跳帧帧：只保留颜色记录（SetClearColor 已保存）
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return;
    }

    VkClearValue clearValue{};
    clearValue.color = {{m_ClearColor.r, m_ClearColor.g, m_ClearColor.b, m_ClearColor.a}};

    if (!m_PassOpen) {
        // 未绑定离屏 FBO 的直渲路径：惰性开启交换链默认 pass。
        // pass 的 loadOp=CLEAR 已经清完整个颜色附件，这里不需要再录 clear 命令。
        if (!BeginDefaultPass(clearValue)) {
            GS_LOG_WARN("Vulkan: 开启默认渲染通道失败，本帧的 Clear 被忽略");
        }
        return;
    }

    // 已在某个 pass 内（默认 pass 或离屏 FBO 的 pass）：清颜色附件 0，范围是当前 pass 的 renderArea。
    // 用 vkCmdClearAttachments 而不是 glClear 的等价物：Vulkan 没有全局 clear 命令。
    VkClearAttachment attachment{};
    attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    attachment.colorAttachment = 0;
    attachment.clearValue = clearValue;

    VkClearRect rect{};
    rect.rect.offset = {0, 0};
    rect.rect.extent = m_PassExtent;
    rect.baseArrayLayer = 0;
    rect.layerCount = 1;
    vkCmdClearAttachments(cmd, 1, &attachment, 1, &rect);
}

void VKDevice::SetViewport(Extent2D size) {
    m_Viewport = size;
}

void VKDevice::OnResize(Extent2D size) {
    // Windows 拖拽改尺寸时同一个尺寸可能连续送两三次事件；尺寸没变就不重复置脏，
    // 否则会连着重建两遍交换链（每次都要 vkDeviceWaitIdle）。
    if (size == m_Viewport) {
        return;
    }
    m_Viewport = size;
    // 不在这里重建交换链：事件处理时上一帧可能还在被 GPU / 呈现引擎使用。
    // 只置脏，由下一个 BeginFrame 统一重建（并 vkDeviceWaitIdle）。
    m_SwapchainDirty = true;
}

bool VKDevice::BeginOffscreenPass(VkRenderPass pass, VkFormat format,
                                  VkFramebuffer framebuffer, VkExtent2D extent,
                                  const VkClearValue* clearValues, u32 clearValueCount,
                                  bool hasDepth) {
    if (!m_InFrame || m_Context == nullptr || pass == VK_NULL_HANDLE ||
        framebuffer == VK_NULL_HANDLE || extent.width == 0 || extent.height == 0 ||
        clearValues == nullptr || clearValueCount == 0 || (hasDepth && clearValueCount < 2)) {
        return false;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return false;
    }

    if (m_PassOpen) {
        // Vulkan 不允许 render pass 重叠：正常编排（BeginFrame → Bind）不会走到这里；
        // 若上层先 Clear（开了默认 pass）再 Bind FBO，先结束前一个通道再开离屏的。
        GS_LOG_WARN("Vulkan: 开启离屏通道前结束了一个未关闭的{}通道",
                    m_PassIsDefault ? "默认" : "离屏");
        vkCmdEndRenderPass(cmd);
        m_PassOpen = false;
        m_PassIsDefault = false;
        m_ActivePass = VK_NULL_HANDLE;
        m_PassFormat = VK_FORMAT_UNDEFINED;
        m_PassHasDepth = false;
    }

    VkRenderPassBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    beginInfo.renderPass = pass;
    beginInfo.framebuffer = framebuffer;
    beginInfo.renderArea.offset = {0, 0};
    beginInfo.renderArea.extent = extent;
    beginInfo.clearValueCount = clearValueCount;
    beginInfo.pClearValues = clearValues;
    vkCmdBeginRenderPass(cmd, &beginInfo, VK_SUBPASS_CONTENTS_INLINE);

    m_PassOpen = true;
    m_PassIsDefault = false;
    m_PassExtent = extent;
    m_ActivePass = pass;
    m_PassFormat = format;
    m_PassHasDepth = hasDepth;
    m_PassFramebuffer = framebuffer;
    m_PassClearCount = clearValueCount > 2 ? 2 : clearValueCount;
    for (u32 i = 0; i < m_PassClearCount; ++i) {
        m_PassClearValues[i] = clearValues[i];
    }
    m_FrameHadRenderPass = true;

    // 与 GLFramebuffer::Bind 的 glViewport(0,0,w,h) 等价：把设备视口改成 FBO 尺寸。
    // （GLDevice::m_Viewport 不会被 glViewport 改，但这里同步记录，后续 pass 按它设动态状态。）
    m_Viewport = Extent2D{static_cast<int>(extent.width), static_cast<int>(extent.height)};
    ApplyViewportAndScissor(extent);
    return true;
}

void VKDevice::EndOffscreenPass() {
    if (!m_InFrame || !m_PassOpen || m_PassIsDefault || m_Context == nullptr) {
        return;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd != VK_NULL_HANDLE) {
        vkCmdEndRenderPass(cmd);
    }
    m_PassOpen = false;
    m_PassIsDefault = false;
    m_ActivePass = VK_NULL_HANDLE;
    m_PassFormat = VK_FORMAT_UNDEFINED;
    m_PassHasDepth = false;
}

void VKDevice::SuspendActivePass() {
    if (!m_InFrame || !m_PassOpen || m_Context == nullptr) {
        return;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd != VK_NULL_HANDLE) {
        vkCmdEndRenderPass(cmd);
    }
    m_Suspended.valid = true;
    m_Suspended.isDefault = m_PassIsDefault;
    m_Suspended.pass = m_ActivePass;
    m_Suspended.framebuffer = m_PassFramebuffer;
    m_Suspended.format = m_PassFormat;
    m_Suspended.extent = m_PassExtent;
    m_Suspended.hasDepth = m_PassHasDepth;
    m_Suspended.clearCount = m_PassClearCount;
    for (u32 i = 0; i < 2; ++i) {
        m_Suspended.clearValues[i] = m_PassClearValues[i];
    }
    m_Suspended.viewport = m_Viewport;
    m_PassOpen = false;
    m_PassIsDefault = false;
    m_ActivePass = VK_NULL_HANDLE;
    m_PassFormat = VK_FORMAT_UNDEFINED;
    m_PassHasDepth = false;
    m_PassFramebuffer = VK_NULL_HANDLE;
    m_PassClearCount = 0;
}

bool VKDevice::ResumeSuspendedPass() {
    if (!m_InFrame || m_Context == nullptr || !m_Suspended.valid || m_PassOpen) {
        return false;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return false;
    }
    VkRenderPassBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    beginInfo.renderPass = m_Suspended.pass;
    beginInfo.framebuffer = m_Suspended.framebuffer;
    beginInfo.renderArea.offset = {0, 0};
    beginInfo.renderArea.extent = m_Suspended.extent;
    beginInfo.clearValueCount = m_Suspended.clearCount;
    beginInfo.pClearValues = m_Suspended.clearValues;
    vkCmdBeginRenderPass(cmd, &beginInfo, VK_SUBPASS_CONTENTS_INLINE);

    m_PassOpen = true;
    m_PassIsDefault = m_Suspended.isDefault;
    m_PassExtent = m_Suspended.extent;
    m_ActivePass = m_Suspended.pass;
    m_PassFormat = m_Suspended.format;
    m_PassHasDepth = m_Suspended.hasDepth;
    m_PassFramebuffer = m_Suspended.framebuffer;
    m_PassClearCount = m_Suspended.clearCount;
    for (u32 i = 0; i < 2; ++i) {
        m_PassClearValues[i] = m_Suspended.clearValues[i];
    }
    m_Viewport = m_Suspended.viewport;
    ApplyViewportAndScissor(m_Suspended.extent);
    m_Suspended.valid = false;
    return true;
}

void VKDevice::EndActivePass() {
    if (!m_InFrame || !m_PassOpen || m_Context == nullptr) {
        return;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd != VK_NULL_HANDLE) {
        vkCmdEndRenderPass(cmd);
    }
    m_PassOpen = false;
    m_PassIsDefault = false;
    m_ActivePass = VK_NULL_HANDLE;
    m_PassFormat = VK_FORMAT_UNDEFINED;
    m_PassHasDepth = false;
}

void VKDevice::ClearDepthAttachment(float depth) {
    if (!m_InFrame || !m_PassOpen || !m_PassHasDepth || m_Context == nullptr) {
        return;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return;
    }

    // Vulkan 没有全局的"清深度"命令：在 pass 内用 vkCmdClearAttachments 清当前 renderArea。
    VkClearAttachment attachment{};
    attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    attachment.colorAttachment = 0;   // 深度清理时忽略
    attachment.clearValue.depthStencil.depth = depth;
    attachment.clearValue.depthStencil.stencil = 0;

    VkClearRect rect{};
    rect.rect.offset = {0, 0};
    rect.rect.extent = m_PassExtent;
    rect.baseArrayLayer = 0;
    rect.layerCount = 1;
    vkCmdClearAttachments(cmd, 1, &attachment, 1, &rect);
}

VkRenderPass VKDevice::EnsureDrawPass(VkFormat* formatOut) {
    if (!m_InFrame || m_Context == nullptr) {
        return VK_NULL_HANDLE;
    }
    if (!m_PassOpen) {
        // 直接渲染到窗口的路径：与 GL 的默认帧缓冲隐式存在同义，第一次绘制时补开默认 pass。
        VkClearValue clearValue{};
        clearValue.color = {{m_ClearColor.r, m_ClearColor.g, m_ClearColor.b, m_ClearColor.a}};
        if (!BeginDefaultPass(clearValue)) {
            return VK_NULL_HANDLE;
        }
    }
    if (formatOut != nullptr) {
        *formatOut = m_PassFormat;
    }
    return m_ActivePass;
}

bool VKDevice::EnsureDefaultPass() {
    VKSwapchain* swapchain = m_Context->Swapchain();
    if (swapchain == nullptr || !swapchain->IsValid()) {
        return false;
    }

    const u32 generation = m_Context->SwapchainGeneration();
    if (m_PassGeneration == generation && m_DefaultPass != VK_NULL_HANDLE &&
        m_DefaultFramebuffers.size() == swapchain->ImageCount()) {
        return true;
    }

    // 交换链已经重建（重建时做过 vkDeviceWaitIdle）：旧 pass/framebuffer 可以立即销毁。
    DestroyDefaultPass();

    const VkDevice device = m_Context->Device();

    VkAttachmentDescription colorAttachment{};
    colorAttachment.format = swapchain->Format();
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // 唯一消费者是呈现引擎：离开 pass 即转到 PRESENT_SRC_KHR，交给 present 信号量同步。
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;

    // 外部（本次提交的 acquire 等待）的同步落在 COLOR_ATTACHMENT_OUTPUT；写入同样等这个阶段。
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
    passInfo.pAttachments = &colorAttachment;
    passInfo.subpassCount = 1;
    passInfo.pSubpasses = &subpass;
    passInfo.dependencyCount = 1;
    passInfo.pDependencies = &dependency;

    if (!GS_VK_CHECK(vkCreateRenderPass(device, &passInfo, nullptr, &m_DefaultPass),
                     "vkCreateRenderPass(默认 pass)")) {
        m_DefaultPass = VK_NULL_HANDLE;
        return false;
    }

    const u32 imageCount = swapchain->ImageCount();
    const VkExtent2D extent = swapchain->Extent();
    m_DefaultFramebuffers.resize(imageCount, VK_NULL_HANDLE);
    for (u32 i = 0; i < imageCount; ++i) {
        VkFramebufferCreateInfo framebufferInfo{};
        framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebufferInfo.renderPass = m_DefaultPass;
        framebufferInfo.attachmentCount = 1;
        const VkImageView view = swapchain->View(i);
        framebufferInfo.pAttachments = &view;
        framebufferInfo.width = extent.width;
        framebufferInfo.height = extent.height;
        framebufferInfo.layers = 1;
        if (!GS_VK_CHECK(vkCreateFramebuffer(device, &framebufferInfo, nullptr,
                                             &m_DefaultFramebuffers[i]),
                         "vkCreateFramebuffer(默认)")) {
            return false;
        }
    }

    m_PassGeneration = generation;
    return true;
}

void VKDevice::DestroyDefaultPass() {
    if (m_PassIsDefault) {
        m_ActivePass = VK_NULL_HANDLE;
        m_PassFormat = VK_FORMAT_UNDEFINED;
    }
    if (m_Context != nullptr && m_Context->Device() != VK_NULL_HANDLE) {
        const VkDevice device = m_Context->Device();
        for (VkFramebuffer framebuffer : m_DefaultFramebuffers) {
            if (framebuffer != VK_NULL_HANDLE) {
                vkDestroyFramebuffer(device, framebuffer, nullptr);
            }
        }
        if (m_DefaultPass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device, m_DefaultPass, nullptr);
            m_DefaultPass = VK_NULL_HANDLE;
        }
    }
    m_DefaultFramebuffers.clear();
}

bool VKDevice::BeginDefaultPass(const VkClearValue& clearValue) {
    if (!m_InFrame || !EnsureDefaultPass()) {
        return false;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return false;
    }
    VKSwapchain* swapchain = m_Context->Swapchain();
    if (swapchain == nullptr || m_ImageIndex >= m_DefaultFramebuffers.size()) {
        return false;
    }

    const VkExtent2D extent = swapchain->Extent();
    VkRenderPassBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    beginInfo.renderPass = m_DefaultPass;
    beginInfo.framebuffer = m_DefaultFramebuffers[m_ImageIndex];
    beginInfo.renderArea.offset = {0, 0};
    beginInfo.renderArea.extent = extent;
    beginInfo.clearValueCount = 1;
    beginInfo.pClearValues = &clearValue;
    vkCmdBeginRenderPass(cmd, &beginInfo, VK_SUBPASS_CONTENTS_INLINE);

    m_PassOpen = true;
    m_PassIsDefault = true;
    m_PassExtent = extent;
    m_ActivePass = m_DefaultPass;
    m_PassFormat = swapchain->Format();
    m_PassHasDepth = false;   // 交换链默认 pass 只有颜色附件
    m_PassFramebuffer = m_DefaultFramebuffers[m_ImageIndex];
    m_PassClearCount = 1;
    m_PassClearValues[0] = clearValue;
    m_FrameHadRenderPass = true;

    // GL 的 glViewport 是立即状态；Vulkan 的 viewport/scissor 是动态状态，只能在 pass 内设置，
    // 所以每次开启 pass 都按设备当前记录的 m_Viewport 重设一次。
    ApplyViewportAndScissor(extent);
    return true;
}

void VKDevice::ApplyViewportAndScissor(VkExtent2D passExtent) {
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return;
    }

    // 视口由 SetViewport / OnResize 维护（对应 GL 的 glViewport 语义）；
    // 还没设过（0 尺寸）时退回整个渲染目标尺寸。
    const int width = m_Viewport.width > 0 ? m_Viewport.width : static_cast<int>(passExtent.width);
    const int height =
        m_Viewport.height > 0 ? m_Viewport.height : static_cast<int>(passExtent.height);

    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(width);
    viewport.height = static_cast<float>(height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    // scissor 始终覆盖整个附件：glClear 不受视口影响，同样不应被裁掉。
    VkRect2D scissor{};
    scissor.offset = {0, 0};
    scissor.extent = passExtent;
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

VkRenderPass VKDevice::GetOrCreateDefaultRenderPass(VkFormat* formatOut) {
    if (!m_Initialized) {
        return VK_NULL_HANDLE;
    }
    if (!EnsureDefaultPass()) {
        return VK_NULL_HANDLE;
    }
    if (formatOut != nullptr) {
        *formatOut = (m_Context != nullptr && m_Context->Swapchain() != nullptr)
                         ? m_Context->Swapchain()->Format()
                         : VK_FORMAT_UNDEFINED;
    }
    return m_DefaultPass;
}

} // namespace vk
} // namespace gs
