#pragma once

// Vulkan 离屏渲染目标（虚拟分辨率 / 3D）：
//   VkImage(R8G8B8A8_UNORM/SRGB) + 可选深度 VkImage(D32_SFLOAT / D24_UNORM_S8_UINT)
//   + VkImageView + VkRenderPass + VkFramebuffer + VMA 分配。
// Bind/Unbind 翻译成当前命令缓冲上的 vkCmdBeginRenderPass / vkCmdEndRenderPass。
//
// depth=true 时 render pass 有两个附件（颜色 + 深度，均 loadOp=CLEAR），Bind 传两个 clearValue；
// depth=false 时与 M4–M6 完全一致（单颜色附件）。深度附件从不需要 CPU 上传或 blit。
//
// 只属于 render/backend/vk/。上层只通过 IFramebuffer 使用；
// VKPresenter 通过内部包装类型 VKColorAttachment 取回本对象以拿到 VkImage（同在 vk 命名空间）。

#include <memory>

#include "render/Framebuffer.h"
#include "render/Texture.h"
#include "render/backend/vk/VKCommon.h"

namespace gs {
namespace vk {

class VKContext;
class VKDevice;
class VKFramebuffer;

// ColorAttachment() 返回的只读纹理视图。M4 只服务 VKPresenter 的 blit / 2D 呈现视图：
// 所有权在 VKFramebuffer，Width/Height/IsValid 委托给它（Resize 后自动跟随新尺寸）。
class VKColorAttachment final : public ITexture {
public:
    explicit VKColorAttachment(VKFramebuffer& owner) noexcept : m_Owner(&owner) {}

    // 不经过采样器（没有描述符集）：Presenter 直接 blit 图像。
    void Bind(u32 slot) const override;
    [[nodiscard]] int Width() const noexcept override;
    [[nodiscard]] int Height() const noexcept override;
    [[nodiscard]] bool IsValid() const noexcept override;
    [[nodiscard]] TextureFormat Format() const noexcept override;

    // 离屏颜色附件的存储由 render pass 写，不接受 CPU 像素上传
    //（与 GL 的 ColorAttachmentTexture 同样的拒绝语义）。
    bool Upload(const Image&) override { return false; }

    [[nodiscard]] const VKFramebuffer* Owner() const noexcept { return m_Owner; }

private:
    VKFramebuffer* m_Owner = nullptr;
};

class VKDepthAttachment final : public ITexture {
public:
    explicit VKDepthAttachment(VKFramebuffer& owner) noexcept : m_Owner(&owner) {}

    void Bind(u32 slot) const override;
    [[nodiscard]] int Width() const noexcept override;
    [[nodiscard]] int Height() const noexcept override;
    [[nodiscard]] bool IsValid() const noexcept override;
    [[nodiscard]] TextureFormat Format() const noexcept override { return TextureFormat::Depth32F; }
    bool Upload(const Image&) override { return false; }

    [[nodiscard]] const VKFramebuffer* Owner() const noexcept { return m_Owner; }

private:
    VKFramebuffer* m_Owner = nullptr;
};

class VKFramebuffer final : public IFramebuffer {
public:
    VKFramebuffer(VKContext& context, VKDevice& device) noexcept;
    ~VKFramebuffer() override;

    VKFramebuffer(const VKFramebuffer&) = delete;
    VKFramebuffer& operator=(const VKFramebuffer&) = delete;

    // 按 desc 创建全部对象；失败时清理已建部分并返回 false（原因已写日志）。
    [[nodiscard]] bool Init(const FramebufferDesc& desc);

    // 在当前帧命令缓冲上开启/结束离屏渲染通道。
    // Bind 前必须已经 BeginFrame（Vulkan 命令缓冲已开始录制）。
    void Bind() const override;
    void Unbind() const override;

    // 重建颜色/深度附件与 framebuffer（render pass 随新的一组一并重建，旧的一组走延迟删除）。
    bool Resize(int width, int height) override;

    [[nodiscard]] const ITexture* ColorAttachment() const override;
    [[nodiscard]] const ITexture* DepthAttachment() const noexcept override {
        return m_UseDepth ? m_DepthAttachment.get() : nullptr;
    }
    // 仅在本 FBO 的离屏 pass 当前处于打开状态时清深度（1.0）；没有深度附件时无操作。
    void ClearDepth() const override;
    [[nodiscard]] bool HasDepth() const noexcept override {
        return m_DepthImage != VK_NULL_HANDLE;
    }
    [[nodiscard]] int Width() const noexcept override { return m_Width; }
    [[nodiscard]] bool Sampleable() const noexcept { return m_Sampleable; }
    [[nodiscard]] TextureFormat ColorFormat() const noexcept { return m_ColorFormat; }
    [[nodiscard]] int Height() const noexcept override { return m_Height; }
    [[nodiscard]] bool IsValid() const noexcept override;

    // M16.0：颜色附件回读为 RGBA8（自顶向下行序）。staging buffer + 一次性提交（复制后等待 fence）。
    [[nodiscard]] bool ReadPixels(std::vector<u8>& out) const override;

    // 供 VKPresenter（同目录内部）取 blit 源。
    [[nodiscard]] VkImage Image() const noexcept { return m_Image; }
    [[nodiscard]] VkImageView ImageView() const noexcept { return m_ImageView; }
    [[nodiscard]] VkFormat Format() const noexcept { return m_Format; }
    [[nodiscard]] VkExtent2D Extent() const noexcept {
        return VkExtent2D{static_cast<u32>(m_Width), static_cast<u32>(m_Height)};
    }

private:
    // 创建 render pass（若尚未创建）+ 颜色/深度图像 + 视图 + framebuffer。
    // 中途失败时由调用方负责 DeferDestroyResources 收尾。
    [[nodiscard]] bool CreateResources(int width, int height);
    // 把当前这一组 GPU 资源整体交给延迟删除队列并清空成员（可重复调用）。
    void DeferDestroyResources();
    // 选择并校验深度格式（D32_SFLOAT 优先，回退 D24_UNORM_S8_UINT）；失败返回 VK_NULL_HANDLE。
    [[nodiscard]] VkFormat PickDepthFormat() const;

    VKContext* m_Context = nullptr;
    VKDevice* m_Device = nullptr;

    VkFormat m_Format = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat m_DepthFormat = VK_FORMAT_UNDEFINED;
    TextureFormat m_ColorFormat = TextureFormat::RGBA8;
    bool m_UseDepth = false;
    bool m_Sampleable = false; // true：颜色附件 pass 结束转 SHADER_READ_ONLY，供 ImGui 采样
    bool m_DepthSampleable = false; // true：深度附件用可采样图像 + 只读布局

    VkRenderPass m_RenderPass = VK_NULL_HANDLE;
    VkFramebuffer m_Framebuffer = VK_NULL_HANDLE;
    VkImage m_Image = VK_NULL_HANDLE;
    VkImageView m_ImageView = VK_NULL_HANDLE;
    VmaAllocation m_Allocation = VK_NULL_HANDLE;

    VkImage m_DepthImage = VK_NULL_HANDLE;
    VkImageView m_DepthImageView = VK_NULL_HANDLE;
    VmaAllocation m_DepthAllocation = VK_NULL_HANDLE;

    std::shared_ptr<VKColorAttachment> m_Attachment;
    std::shared_ptr<VKDepthAttachment> m_DepthAttachment;
    int m_Width = 0;
    int m_Height = 0;
};

} // namespace vk
} // namespace gs
