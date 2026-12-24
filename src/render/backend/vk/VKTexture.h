#pragma once

// Vulkan 纹理：VkImage + VMA 分配 + VkImageView + VkSampler + 描述符集（set 0 / binding 0）。
// 像素经 VMA staging 缓冲 + 一次性提交上传（含可选的 mipmap 生成）；
// Upload() 原地更新内容，尺寸变化时重建 image/view 并对同一描述符集做 vkUpdateDescriptorSets。
//
// 只属于 render/backend/vk/；上层通过 ITexture 使用。

#include <memory>

#include "render/Texture.h"
#include "render/backend/vk/VKCommon.h"

namespace gs {

struct Image;

namespace vk {

class VKContext;

class VKTexture final : public ITexture {
public:
    VKTexture(VKContext& context, const Image& image, const TextureDesc& desc);
    ~VKTexture() override;

    VKTexture(const VKTexture&) = delete;
    VKTexture& operator=(const VKTexture&) = delete;

    // 采样器绑定只由 VKRenderer2D 在绘制时通过描述符集完成，这里不做任何事。
    void Bind(u32 slot) const override;

    [[nodiscard]] int Width() const noexcept override { return m_Width; }
    [[nodiscard]] int Height() const noexcept override { return m_Height; }
    [[nodiscard]] bool IsValid() const noexcept override;
    bool Upload(const Image& image) override;

    // 供 VKRenderer2D 切换纹理时绑定 set 0。
    [[nodiscard]] VkDescriptorSet DescriptorSet() const noexcept { return m_DescriptorSet; }
    [[nodiscard]] VkImageView ImageView() const noexcept { return m_ImageView; }

private:
    struct ImageResource {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    [[nodiscard]] bool CreateImageResource(int width, int height, ImageResource* out);
    // 把 RGBA8 像素上传进 target：布局转 TRANSFER_DST → 拷贝 → (mipmap 链) → SHADER_READ_ONLY。
    // oldLayout 是上传前整张图像的布局（新建为 UNDEFINED，原地更新为 SHADER_READ_ONLY）。
    [[nodiscard]] bool RecordUpload(const Image& image, VkImage target, int mipLevels,
                                    VkImageLayout oldLayout);
    void WriteDescriptor(VkImageView view);
    // 旧资源交给延迟删除队列（GPU 可能仍在用）；设备已销毁时直接忽略。
    void DeferDestroyResource(const ImageResource& resource);

    VKContext* m_Context = nullptr;
    VkFormat m_Format = VK_FORMAT_R8G8B8A8_UNORM;
    TextureFilter m_Filter = TextureFilter::Nearest;
    bool m_Mipmap = false;

    VkSampler m_Sampler = VK_NULL_HANDLE;
    VkDescriptorSet m_DescriptorSet = VK_NULL_HANDLE;

    VkImage m_Image = VK_NULL_HANDLE;
    VmaAllocation m_Allocation = VK_NULL_HANDLE;
    VkImageView m_ImageView = VK_NULL_HANDLE;
    int m_Width = 0;
    int m_Height = 0;
    int m_MipLevels = 1;
};

[[nodiscard]] std::shared_ptr<ITexture> CreateTexture(VKContext& context, const Image& image,
                                                      const TextureDesc& desc);

} // namespace vk
} // namespace gs
