#include "render/backend/vk/VKPresenter.h"

#include "core/Log.h"
#include "render/backend/vk/VKFramebuffer.h"
#include "render/backend/vk/VKDevice.h"
#include "render/backend/vk/VKSwapchain.h"

#include <algorithm>

namespace gs {
namespace vk {
namespace {

// 交换链图像要作为 vkCmdBlitImage 的目标，格式必须支持 BLIT_DST。
[[nodiscard]] bool SupportsBlitDst(VkPhysicalDevice physical, VkFormat format) {
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(physical, format, &props);
    return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;
}

// 把目标方向上的裁剪区间（相对目标矩形起点）映射回源图像像素区间。
// 目标比源大（整数倍放大）时用 floor/ceil 保证目标露出的任何一点都至少对应一个源像素：
// Vulkan 要求 VkImageBlit 的源区间非空，不能像 GL 的 viewport 那样直接给零宽度。
[[nodiscard]] int MapClipToSource(int dstRelative, int dstSize, int srcSize, bool roundUp) noexcept {
    const i64 numerator = static_cast<i64>(dstRelative) * static_cast<i64>(srcSize);
    if (roundUp) {
        return static_cast<int>((numerator + dstSize - 1) / dstSize);
    }
    return static_cast<int>(numerator / dstSize);
}

} // namespace

VKPresenter::VKPresenter(VKContext& context, VKDevice& device)
    : m_Context(&context), m_Device(&device) {
    if (!context.IsValid() || context.Swapchain() == nullptr || !context.Swapchain()->IsValid()) {
        GS_LOG_ERROR("Presenter: Vulkan 交换链未就绪，无法创建呈现器");
        return;
    }

    const VkFormat format = context.Swapchain()->Format();
    m_CheckedFormat = format;
    m_FormatBlitOk = SupportsBlitDst(context.PhysicalDevice(), format);
    if (!m_FormatBlitOk) {
        GS_LOG_ERROR("Presenter: 交换链格式 {} 不支持 BLIT_DST，无法用 Blit 呈现",
                     FormatName(format));
        return;
    }

    m_Valid = true;
    GS_LOG_INFO("Presenter 已就绪（Vulkan：清黑 + 最近邻 Blit + 整数倍缩放 letterbox）");
}

void VKPresenter::Present(const ITexture& source, Extent2D windowSize) const {
    if (!m_Valid || m_Context == nullptr || m_Device == nullptr) {
        return;
    }
    if (!m_Device->InFrame() || windowSize.IsEmpty()) {
        return;
    }

    // 源必须来自 VKFramebuffer 的颜色附件（Application 编排保证）；
    // 拿不到 VkImage 就不录任何命令，保持与 GL 的"非有效源直接返回"一致。
    const auto* attachment = dynamic_cast<const VKColorAttachment*>(&source);
    if (attachment == nullptr) {
        GS_LOG_WARN("Presenter: Present 源不是 Vulkan 离屏 FBO 的颜色附件，跳过本次呈现");
        return;
    }
    const VKFramebuffer* framebuffer = attachment->Owner();
    VKSwapchain* swapchain = m_Context->Swapchain();
    if (framebuffer == nullptr || !framebuffer->IsValid() || swapchain == nullptr ||
        !swapchain->IsValid()) {
        return;
    }

    const VkCommandBuffer cmd = m_Device->FrameCommandBuffer();
    const u32 imageIndex = m_Device->CurrentImageIndex();
    if (cmd == VK_NULL_HANDLE || imageIndex >= swapchain->ImageCount()) {
        return;
    }

    const VkFormat dstFormat = swapchain->Format();
    if (dstFormat != m_CheckedFormat) {
        // 交换链重建后换了格式：重新确认一次能否作 Blit 目标。
        m_CheckedFormat = dstFormat;
        m_FormatBlitOk = SupportsBlitDst(m_Context->PhysicalDevice(), dstFormat);
        if (!m_FormatBlitOk) {
            GS_LOG_ERROR("Presenter: 重建后的交换链格式 {} 不支持 BLIT_DST，无法呈现",
                         FormatName(dstFormat));
        }
    }
    if (!m_FormatBlitOk) {
        return;
    }

    const VkImage srcImage = framebuffer->Image();
    const VkImage dstImage = swapchain->Image(imageIndex);
    const VkExtent2D dstExtent = swapchain->Extent();
    const int srcW = framebuffer->Width();
    const int srcH = framebuffer->Height();
    if (srcImage == VK_NULL_HANDLE || dstImage == VK_NULL_HANDLE || dstExtent.width == 0 ||
        dstExtent.height == 0 || srcW <= 0 || srcH <= 0) {
        return;
    }

    // 防御：此时不应有开着的 render pass（Application 先 Unbind 再 Present）。
    // 若确实开着（例如绕过编排直接调用），先结束它——render pass 内不允许做图像 barrier。
    m_Device->EndActivePass();

    // ---- 目标矩形：与 GL Presenter 共用同一个 ComputePresentRect（整数倍 + 居中）----
    const PresentRect rect = ComputePresentRect(Extent2D{srcW, srcH}, windowSize);
    if (rect.width <= 0 || rect.height <= 0) {
        return;
    }
    // PresentRect 的 y 从窗口底边量起（GL viewport 原点在左下），Vulkan 图像坐标原点在左上：
    // 显式翻转。居中时上下黑边等宽、数值恰好相等，但不要依赖这个巧合（将来若改贴角呈现）。
    const int dstX0 = rect.x;
    const int dstY0 = windowSize.height - rect.y - rect.height;
    const int dstX1 = dstX0 + rect.width;
    const int dstY1 = dstY0 + rect.height;

    // ---- 与交换链实际尺寸求交 ----
    // GL 的越界 viewport 由驱动自动裁掉；Vulkan 的 VkImageBlit 目标偏移必须 >= 0 且落在
    // 图像内（负偏移直接触发校验错误），所以小窗口时手动裁剪目标矩形并同比裁剪源区间。
    const int clipX0 = std::max(dstX0, 0);
    const int clipY0 = std::max(dstY0, 0);
    const int clipX1 = std::min(dstX1, static_cast<int>(dstExtent.width));
    const int clipY1 = std::min(dstY1, static_cast<int>(dstExtent.height));
    const bool hasBlit = clipX1 > clipX0 && clipY1 > clipY0;

    const auto barrier = [cmd](VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
                               VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
                               VkPipelineStageFlags dstStage, VkAccessFlags dstAccess) {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = srcAccess;
        b.dstAccessMask = dstAccess;
        b.oldLayout = oldLayout;
        b.newLayout = newLayout;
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

    constexpr VkImageSubresourceRange kColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    // ① 交换链图像 → TRANSFER_DST。oldLayout=UNDEFINED 表示丢弃旧内容：
    //    下一步立刻整窗清黑，上一帧/呈现引擎里的内容没有保留价值。
    //    对交换链图像的首个写入是 TRANSFER，SubmitAndPresent 的等待阶段包含 TRANSFER_BIT。
    barrier(dstImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

    // ② 整窗清黑 = letterbox 的黑边（GL: glViewport(0,0,winW,winH) + glClearColor(0,0,0,1) + glClear）。
    //    清整张交换链图像而不是只清目标矩形外：目标矩形随后会被 blit 完整覆盖。
    const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
    vkCmdClearColorImage(cmd, dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1,
                         &kColorRange);

    // ③ 离屏图像 → 目标矩形（最近邻 blit）。
    if (hasBlit) {
        // 离屏 pass 结束时已把布局转到 TRANSFER_SRC_OPTIMAL，但跨 pass 的存储可见性
        // 仍要一条显式依赖：颜色写入（COLOR_ATTACHMENT_OUTPUT）→ 传输读取（TRANSFER）。
        barrier(srcImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);

        const int dstW = rect.width;
        const int dstH = rect.height;
        int srcX0 = MapClipToSource(clipX0 - dstX0, dstW, srcW, false);
        int srcX1 = MapClipToSource(clipX1 - dstX0, dstW, srcW, true);
        int srcY0 = MapClipToSource(clipY0 - dstY0, dstH, srcH, false);
        int srcY1 = MapClipToSource(clipY1 - dstY0, dstH, srcH, true);
        srcX0 = std::clamp(srcX0, 0, srcW - 1);
        srcY0 = std::clamp(srcY0, 0, srcH - 1);
        srcX1 = std::clamp(srcX1, srcX0 + 1, srcW);
        srcY1 = std::clamp(srcY1, srcY0 + 1, srcH);

        VkImageBlit region{};
        region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.srcSubresource.mipLevel = 0;
        region.srcSubresource.baseArrayLayer = 0;
        region.srcSubresource.layerCount = 1;
        region.srcOffsets[0] = {srcX0, srcY0, 0};
        region.srcOffsets[1] = {srcX1, srcY1, 1};
        region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.dstSubresource.mipLevel = 0;
        region.dstSubresource.baseArrayLayer = 0;
        region.dstSubresource.layerCount = 1;
        region.dstOffsets[0] = {clipX0, clipY0, 0};
        region.dstOffsets[1] = {clipX1, clipY1, 1};
        // NEAREST：整数倍放大逐像素复制，等价 GL 的 GL_NEAREST 采样，不糊边。
        vkCmdBlitImage(cmd, srcImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstImage,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_NEAREST);
    }

    // ④ 交换链图像 → PRESENT_SRC_KHR：写完成后交给 present 引擎，
    //    同步由 SubmitAndPresent 里 signal 的 renderFinished 信号量保证。
    barrier(dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);

    // 本帧已直接写完交换链图像：EndFrame 不要再补默认清屏 pass，否则会盖掉呈现结果。
    m_Device->MarkSwapchainWritten();
}

} // namespace vk
} // namespace gs
