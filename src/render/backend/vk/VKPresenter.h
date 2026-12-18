#pragma once

// Vulkan 呈现器：把离屏 FBO 的颜色附件按整数倍缩放 + 居中黑边呈现到当前交换链图像。
// 不用着色器/管线/顶点缓冲：清黑用 vkCmdClearColorImage，缩放用 vkCmdBlitImage(VK_FILTER_NEAREST)。
//
// 只属于 render/backend/vk/，由 VKBackend::CreatePresenter 用 VKContext + VKDevice 构造。
// Present 在当前帧命令缓冲里录制（Application 在 Unbind 之后、EndFrame 之前调用），
// 完成后通知 VKDevice 本帧交换链已被写入，EndFrame 不再补默认清屏 pass。

#include "render/Presenter.h"
#include "render/backend/vk/VKCommon.h"

namespace gs {
namespace vk {

class VKContext;
class VKDevice;

class VKPresenter final : public IPresenter {
public:
    VKPresenter(VKContext& context, VKDevice& device);
    ~VKPresenter() override = default;

    VKPresenter(const VKPresenter&) = delete;
    VKPresenter& operator=(const VKPresenter&) = delete;

    void Present(const ITexture& source, Extent2D windowSize) const override;

    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

private:
    VKContext* m_Context = nullptr;
    VKDevice* m_Device = nullptr;
    bool m_Valid = false;

    // 交换链格式随重建可能变化：按格式缓存一次 BLIT_DST 查询结果，避免每帧重复查询/刷日志。
    mutable VkFormat m_CheckedFormat = VK_FORMAT_UNDEFINED;
    mutable bool m_FormatBlitOk = false;
};

} // namespace vk
} // namespace gs
