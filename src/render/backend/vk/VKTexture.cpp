#include "render/backend/vk/VKTexture.h"

#include "assets/Image.h"
#include "core/Log.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace gs {
namespace vk {
namespace {

int CalculateMipLevels(int width, int height) noexcept {
    int size = std::max(width, height);
    int levels = 1;
    while (size > 1) {
        size /= 2;
        ++levels;
    }
    return levels;
}

VkFilter ToVkMagFilter(TextureFilter filter) noexcept {
    return filter == TextureFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
}

VkFilter ToVkMinFilter(TextureFilter filter) noexcept {
    return filter == TextureFilter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
}

VkSamplerAddressMode ToVkAddressMode(TextureWrap wrap) noexcept {
    return wrap == TextureWrap::Repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT
                                       : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
}

} // namespace

VKTexture::VKTexture(VKContext& context, const Image& image, const TextureDesc& desc)
    : m_Context(&context) {
    if (desc.format != TextureFormat::RGBA8 || desc.layers != 1 || desc.compare) {
        GS_LOG_ERROR("CreateTexture: 带像素数据的路径仅支持 RGBA8/单层/无 compare（新格式请用 "
                     "CreateEmptyTexture）");
        return;
    }
    if (image.Empty()) {
        GS_LOG_ERROR("CreateTexture: Image 为空");
        return;
    }
    if (image.channels != 4) {
        GS_LOG_ERROR("CreateTexture: 需要 RGBA 图像，实际 {} 通道（请用 LoadImage 默认参数）",
                     image.channels);
        return;
    }

    const int width = desc.width != 0 ? desc.width : image.width;
    const int height = desc.height != 0 ? desc.height : image.height;
    if (width != image.width || height != image.height) {
        GS_LOG_ERROR("CreateTexture: desc 尺寸 {}x{} 与 Image {}x{} 不一致", width, height,
                     image.width, image.height);
        return;
    }

    if (!context.IsValid() || context.Allocator() == VK_NULL_HANDLE ||
        context.TextureSetLayout() == VK_NULL_HANDLE) {
        GS_LOG_ERROR("CreateTexture: Vulkan 上下文/描述符布局未就绪");
        return;
    }

    m_Format = desc.sRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    m_Filter = desc.filter;
    m_Mipmap = desc.mipmap;
    m_FormatKind = TextureFormat::RGBA8;
    m_Layers = 1;
    m_Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    m_SampleLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // 纹理要能被采样、被 staging 拷贝写入；mipmap 还要能作为 blit 源与目标。
    VkFormatProperties formatProps{};
    vkGetPhysicalDeviceFormatProperties(context.PhysicalDevice(), m_Format, &formatProps);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if (m_Mipmap) {
        need |= VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    }
    if ((formatProps.optimalTilingFeatures & need) != need) {
        GS_LOG_ERROR("CreateTexture: 设备格式 {} 不支持采样/上传所需特性（0x{:X}，需要 0x{:X}）",
                     FormatName(m_Format), static_cast<u32>(formatProps.optimalTilingFeatures),
                     static_cast<u32>(need));
        return;
    }

    const VkDevice device = context.Device();
    const VmaAllocator allocator = context.Allocator();

    // ---- 采样器 ----
    // 与 GLTexture 等价：min/mag 可分离（LinearMinify 缩小线性、放大最近邻）；
    // 有 mipmap 时 mipmapMode 跟随缩小过滤（Linear / LinearMinify → LINEAR,
    // Nearest → NEAREST）。
    const VkSamplerCreateInfo samplerInfo = [&]() {
        VkSamplerCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        info.magFilter = ToVkMagFilter(desc.filter);
        info.minFilter = ToVkMinFilter(desc.filter);
        info.mipmapMode = desc.filter == TextureFilter::Nearest
                              ? VK_SAMPLER_MIPMAP_MODE_NEAREST
                              : VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.addressModeU = ToVkAddressMode(desc.wrap);
        info.addressModeV = ToVkAddressMode(desc.wrap);
        info.addressModeW = ToVkAddressMode(desc.wrap);
        info.mipLodBias = 0.0f;
        info.anisotropyEnable = VK_FALSE;
        info.maxAnisotropy = 1.0f;
        info.compareEnable = VK_FALSE;
        info.compareOp = VK_COMPARE_OP_ALWAYS;
        info.minLod = 0.0f;
        info.maxLod = desc.mipmap ? VK_LOD_CLAMP_NONE : 0.0f;
        info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        info.unnormalizedCoordinates = VK_FALSE;
        return info;
    }();
    if (!GS_VK_CHECK(vkCreateSampler(device, &samplerInfo, nullptr, &m_Sampler),
                     "vkCreateSampler(纹理)")) {
        m_Sampler = VK_NULL_HANDLE;
        return;
    }

    // ---- 描述符集（布局与着色器共用上下文里同一个 set 0 布局）----
    m_DescriptorSet = context.AllocateTextureDescriptorSet();
    if (m_DescriptorSet == VK_NULL_HANDLE) {
        // 原因已由 AllocateTextureDescriptorSet 写日志；清理采样器。
        vkDestroySampler(device, m_Sampler, nullptr);
        m_Sampler = VK_NULL_HANDLE;
        return;
    }

    // ---- 图像 + 视图 ----
    ImageResource resource;
    if (!CreateImageResource(width, height, &resource)) {
        DeferDestroyResource(resource);
        vkDestroySampler(device, m_Sampler, nullptr);
        m_Sampler = VK_NULL_HANDLE;
        // 描述符集随池统一释放，不单独回收。
        m_DescriptorSet = VK_NULL_HANDLE;
        return;
    }

    const int mipLevels = m_Mipmap ? CalculateMipLevels(width, height) : 1;
    if (!RecordUpload(image, resource.image, mipLevels, VK_IMAGE_LAYOUT_UNDEFINED)) {
        DeferDestroyResource(resource);
        vkDestroySampler(device, m_Sampler, nullptr);
        m_Sampler = VK_NULL_HANDLE;
        m_DescriptorSet = VK_NULL_HANDLE;
        return;
    }

    m_Image = resource.image;
    m_Allocation = resource.allocation;
    m_ImageView = resource.view;
    m_Width = width;
    m_Height = height;
    m_MipLevels = mipLevels;

    WriteDescriptor(m_ImageView, m_SampleLayout);
}

VKTexture::VKTexture(VKContext& context, int width, int height, const TextureDesc& desc)
    : m_Context(&context) {
    if (width <= 0 || height <= 0) {
        GS_LOG_ERROR("CreateEmptyTexture: 尺寸非法 ({}x{})", width, height);
        return;
    }
    if (desc.layers < 1 || desc.layers > 256) {
        GS_LOG_ERROR("CreateEmptyTexture: layers 非法（{}，允许 1..256）", desc.layers);
        return;
    }
    if (desc.compare && desc.format != TextureFormat::Depth32F) {
        GS_LOG_ERROR("CreateEmptyTexture: compare 仅支持 Depth32F（当前格式 {}）",
                     static_cast<int>(desc.format));
        return;
    }
    if (!context.IsValid() || context.Allocator() == VK_NULL_HANDLE ||
        context.TextureSetLayout() == VK_NULL_HANDLE || context.Device() == VK_NULL_HANDLE) {
        GS_LOG_ERROR("CreateEmptyTexture: Vulkan 上下文/描述符布局未就绪");
        return;
    }

    VkImageUsageFlags usage = 0;
    switch (desc.format) {
        case TextureFormat::RGBA8:
            m_Format = desc.sRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
            m_Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            m_SampleLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            break;
        case TextureFormat::RGBA16F:
            m_Format = VK_FORMAT_R16G16B16A16_SFLOAT;
            m_Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            m_SampleLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            break;
        case TextureFormat::R16F:
            m_Format = VK_FORMAT_R16_SFLOAT;
            m_Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            m_SampleLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            break;
        case TextureFormat::Depth32F:
            m_Format = VK_FORMAT_D32_SFLOAT;
            m_Aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
            m_SampleLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
            usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            break;
        default:
            GS_LOG_ERROR("CreateEmptyTexture: 未知纹理格式（{}）", static_cast<int>(desc.format));
            return;
    }

    // 设备格式能力校验：采样是硬需求，颜色/深度附件按上面 usage 一并校验。
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(context.PhysicalDevice(), m_Format, &props);
    const VkFormatFeatureFlags need =
        (m_Aspect == VK_IMAGE_ASPECT_DEPTH_BIT
             ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
             : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((props.optimalTilingFeatures & need) != need) {
        GS_LOG_ERROR("CreateEmptyTexture: 设备格式 {} 缺少所需特性（0x{:X}，需要 0x{:X}）",
                     FormatName(m_Format), static_cast<u32>(props.optimalTilingFeatures),
                     static_cast<u32>(need));
        return;
    }

    const VkDevice device = context.Device();
    const VmaAllocator allocator = context.Allocator();

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = ToVkMagFilter(desc.filter);
    samplerInfo.minFilter = ToVkMinFilter(desc.filter);
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = ToVkAddressMode(desc.wrap);
    samplerInfo.addressModeV = ToVkAddressMode(desc.wrap);
    samplerInfo.addressModeW = ToVkAddressMode(desc.wrap);
    samplerInfo.mipLodBias = 0.0f;
    samplerInfo.anisotropyEnable = VK_FALSE;
    samplerInfo.maxAnisotropy = 1.0f;
    samplerInfo.compareEnable = desc.compare ? VK_TRUE : VK_FALSE;
    samplerInfo.compareOp = desc.compare ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_ALWAYS;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = 0.0f;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    samplerInfo.unnormalizedCoordinates = VK_FALSE;
    if (!GS_VK_CHECK(vkCreateSampler(device, &samplerInfo, nullptr, &m_Sampler),
                     "vkCreateSampler(空纹理)")) {
        m_Sampler = VK_NULL_HANDLE;
        return;
    }

    m_DescriptorSet = context.AllocateTextureDescriptorSet();
    if (m_DescriptorSet == VK_NULL_HANDLE) {
        vkDestroySampler(device, m_Sampler, nullptr);
        m_Sampler = VK_NULL_HANDLE;
        return;
    }

    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = m_Format;
    imageInfo.extent = {static_cast<u32>(width), static_cast<u32>(height), 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = static_cast<u32>(desc.layers);
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = usage;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    ImageResource resource;
    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (!GS_VK_CHECK(vmaCreateImage(allocator, &imageInfo, &allocInfo, &resource.image,
                                    &resource.allocation, nullptr),
                     "vmaCreateImage(空纹理)")) {
        resource.image = VK_NULL_HANDLE;
        resource.allocation = VK_NULL_HANDLE;
        vkDestroySampler(device, m_Sampler, nullptr);
        m_Sampler = VK_NULL_HANDLE;
        m_DescriptorSet = VK_NULL_HANDLE;
        return;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = resource.image;
    viewInfo.viewType = desc.layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = m_Format;
    viewInfo.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                           VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    viewInfo.subresourceRange.aspectMask = m_Aspect;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = static_cast<u32>(desc.layers);
    if (!GS_VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &resource.view),
                     "vkCreateImageView(空纹理)")) {
        resource.view = VK_NULL_HANDLE;
        vmaDestroyImage(allocator, resource.image, resource.allocation);
        resource.image = VK_NULL_HANDLE;
        resource.allocation = VK_NULL_HANDLE;
        vkDestroySampler(device, m_Sampler, nullptr);
        m_Sampler = VK_NULL_HANDLE;
        m_DescriptorSet = VK_NULL_HANDLE;
        return;
    }

    // 一次性提交把图像从 UNDEFINED 转到采样布局（空纹理无内容，只需布局合法）。
    const VkImageLayout targetLayout = m_SampleLayout;
    const VkImageAspectFlags aspect = m_Aspect;
    const bool transitioned = context.ImmediateSubmit([&](VkCommandBuffer cmd) -> bool {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = targetLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = resource.image;
        barrier.subresourceRange.aspectMask = aspect;
        barrier.subresourceRange.baseMipLevel = 0;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.baseArrayLayer = 0;
        barrier.subresourceRange.layerCount = static_cast<u32>(desc.layers);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        return true;
    });
    if (!transitioned) {
        DeferDestroyResource(resource);
        vkDestroySampler(device, m_Sampler, nullptr);
        m_Sampler = VK_NULL_HANDLE;
        m_DescriptorSet = VK_NULL_HANDLE;
        return;
    }

    m_Image = resource.image;
    m_Allocation = resource.allocation;
    m_ImageView = resource.view;
    m_Width = width;
    m_Height = height;
    m_MipLevels = 1;
    m_Layers = desc.layers;
    m_FormatKind = desc.format;
    m_Filter = desc.filter;
    m_Mipmap = false;
    m_Empty = true;

    WriteDescriptor(m_ImageView, m_SampleLayout);
}

VKTexture::~VKTexture() {
    if (m_Context == nullptr) {
        return;
    }
    const ImageResource resource{m_Image, m_Allocation, m_ImageView};
    DeferDestroyResource(resource);
    if (m_Sampler != VK_NULL_HANDLE && m_Context->Device() != VK_NULL_HANDLE) {
        const VkDevice device = m_Context->Device();
        const VkSampler sampler = m_Sampler;
        m_Context->DeferDestroy([device, sampler]() { vkDestroySampler(device, sampler, nullptr); });
    }
    m_Image = VK_NULL_HANDLE;
    m_Allocation = VK_NULL_HANDLE;
    m_ImageView = VK_NULL_HANDLE;
    m_Sampler = VK_NULL_HANDLE;
    m_DescriptorSet = VK_NULL_HANDLE;
    m_Context = nullptr;
}

void VKTexture::Bind(u32 slot) const {    // Vulkan 的纹理绑定由 VKRenderer2D 在绘制时按 SpriteDrawCommand 切描述符集完成。
    GS_UNUSED(slot);
}

VkImageView VKTexture::CreateLayerView(u32 layer) const {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE || m_Image == VK_NULL_HANDLE ||
        layer >= static_cast<u32>(m_Layers)) {
        return VK_NULL_HANDLE;
    }
    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = m_Image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = m_Format;
    viewInfo.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                           VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    viewInfo.subresourceRange.aspectMask = m_Aspect;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.baseArrayLayer = layer;
    viewInfo.subresourceRange.layerCount = 1;
    VkImageView view = VK_NULL_HANDLE;
    if (!GS_VK_CHECK(vkCreateImageView(m_Context->Device(), &viewInfo, nullptr, &view),
                     "vkCreateImageView(阴影层)")) {
        return VK_NULL_HANDLE;
    }
    return view;
}

bool VKTexture::IsValid() const noexcept {
    return m_Context != nullptr && m_DescriptorSet != VK_NULL_HANDLE &&
           m_Image != VK_NULL_HANDLE && m_ImageView != VK_NULL_HANDLE &&
           m_Sampler != VK_NULL_HANDLE && m_Width > 0 && m_Height > 0;
}

bool VKTexture::CreateImageResource(int width, int height, ImageResource* out) {
    out->image = VK_NULL_HANDLE;
    out->allocation = VK_NULL_HANDLE;
    out->view = VK_NULL_HANDLE;

    const VkDevice device = m_Context->Device();
    const VmaAllocator allocator = m_Context->Allocator();
    const int mipLevels = m_Mipmap ? CalculateMipLevels(width, height) : 1;

    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = m_Format;
    imageInfo.extent = {static_cast<u32>(width), static_cast<u32>(height), 1};
    imageInfo.mipLevels = static_cast<u32>(mipLevels);
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    // TRANSFER_DST：staging 拷贝写入；SAMPLED：片元着色器采样；
    // TRANSFER_SRC：有 mipmap 时逐级 vkCmdBlitImage 需要它作源。
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (m_Mipmap) {
        imageInfo.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    if (!GS_VK_CHECK(vmaCreateImage(allocator, &imageInfo, &allocInfo, &out->image,
                                    &out->allocation, nullptr),
                     "vmaCreateImage(纹理)")) {
        out->image = VK_NULL_HANDLE;
        out->allocation = VK_NULL_HANDLE;
        return false;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = out->image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = m_Format;
    viewInfo.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                           VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = static_cast<u32>(mipLevels);
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = 1;
    if (!GS_VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &out->view),
                     "vkCreateImageView(纹理)")) {
        out->view = VK_NULL_HANDLE;
        vmaDestroyImage(allocator, out->image, out->allocation);
        out->image = VK_NULL_HANDLE;
        out->allocation = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool VKTexture::RecordUpload(const Image& image, VkImage target, int mipLevels,
                             VkImageLayout oldLayout) {
    const VkDevice device = m_Context->Device();
    const VmaAllocator allocator = m_Context->Allocator();

    const int width = image.width;
    const int height = image.height;
    const std::size_t imageBytes =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    if (image.pixels.size() < imageBytes) {
        GS_LOG_ERROR("Vulkan: 纹理像素数据不足（{}x{} RGBA 需要 {} 字节，实际 {}）", width, height,
                     imageBytes, image.pixels.size());
        return false;
    }

    // ---- staging 缓冲（host-visible + mapped），像素拷贝后一次性提交 ----
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = imageBytes;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                      VMA_ALLOCATION_CREATE_MAPPED_BIT;

    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation stagingAllocation = VK_NULL_HANDLE;
    VmaAllocationInfo stagingInfo{};
    if (!GS_VK_CHECK(vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &staging,
                                     &stagingAllocation, &stagingInfo),
                     "vmaCreateBuffer(staging)")) {
        return false;
    }
    if (stagingInfo.pMappedData == nullptr) {
        GS_LOG_ERROR("Vulkan: staging 缓冲映射失败（pMappedData 为空）");
        vmaDestroyBuffer(allocator, staging, stagingAllocation);
        return false;
    }
    std::memcpy(stagingInfo.pMappedData, image.pixels.data(), imageBytes);
    vmaFlushAllocation(allocator, stagingAllocation, 0, imageBytes);

    const bool uploaded = m_Context->ImmediateSubmit([&](VkCommandBuffer cmd) -> bool {
        const auto barrier = [cmd](VkImage img, VkImageLayout oldL, VkImageLayout newL,
                                   u32 baseMip, u32 levelCount, VkPipelineStageFlags srcStage,
                                   VkAccessFlags srcAccess, VkPipelineStageFlags dstStage,
                                   VkAccessFlags dstAccess) {
            VkImageMemoryBarrier b{};
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.srcAccessMask = srcAccess;
            b.dstAccessMask = dstAccess;
            b.oldLayout = oldL;
            b.newLayout = newL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = img;
            b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            b.subresourceRange.baseMipLevel = baseMip;
            b.subresourceRange.levelCount = levelCount;
            b.subresourceRange.baseArrayLayer = 0;
            b.subresourceRange.layerCount = 1;
            vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
        };

        // ① 整图 → TRANSFER_DST。新建时旧内容不存在（UNDEFINED），复用旧内容也无保留价值。
        const VkPipelineStageFlags srcStage = (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED)
                                                  ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                                                  : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        const VkAccessFlags srcAccess =
            (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) ? 0 : VK_ACCESS_SHADER_READ_BIT;
        barrier(target, oldLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                static_cast<u32>(mipLevels), srcStage, srcAccess, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT);

        // ② staging → mip 0。
        VkBufferImageCopy region{};
        region.bufferOffset = 0;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = 0;
        region.imageSubresource.baseArrayLayer = 0;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = {0, 0, 0};
        region.imageExtent = {static_cast<u32>(width), static_cast<u32>(height), 1};
        vkCmdCopyBufferToImage(cmd, staging, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                               &region);

        if (mipLevels <= 1) {
            // ③ 无 mipmap：直接交给片元着色器采样。
            barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            return true;
        }

        // ③ 有 mipmap：整图先转 TRANSFER_SRC，再逐级 blit 生成。
        barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, static_cast<u32>(mipLevels),
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);

        const VkFilter filter = ToVkMinFilter(m_Filter);
        int prevWidth = width;
        int prevHeight = height;
        for (int level = 1; level < mipLevels; ++level) {
            const int curWidth = std::max(1, prevWidth / 2);
            const int curHeight = std::max(1, prevHeight / 2);

            // 目标级此时（整图转换后）在 TRANSFER_SRC：先切到 TRANSFER_DST 才能被 blit 写入。
            barrier(target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<u32>(level), 1,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT);

            VkImageBlit blit{};
            blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.srcSubresource.mipLevel = static_cast<u32>(level - 1);
            blit.srcSubresource.baseArrayLayer = 0;
            blit.srcSubresource.layerCount = 1;
            blit.srcOffsets[0] = {0, 0, 0};
            blit.srcOffsets[1] = {prevWidth, prevHeight, 1};
            blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.dstSubresource.mipLevel = static_cast<u32>(level);
            blit.dstSubresource.baseArrayLayer = 0;
            blit.dstSubresource.layerCount = 1;
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {curWidth, curHeight, 1};
            vkCmdBlitImage(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);

            // 写好的这一级转为 TRANSFER_SRC，供下一级 blit 采样，并保持到最终统一转换。
            barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, static_cast<u32>(level), 1,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);

            prevWidth = curWidth;
            prevHeight = curHeight;
        }

        // ④ 整图 → SHADER_READ_ONLY，交给片元着色器。
        barrier(target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, static_cast<u32>(mipLevels),
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        return true;
    });

    vmaDestroyBuffer(allocator, staging, stagingAllocation);
    if (!uploaded) {
        GS_LOG_ERROR("Vulkan: 纹理上传失败（{}x{}）", width, height);
        return false;
    }
    return true;
}

void VKTexture::WriteDescriptor(VkImageView view, VkImageLayout layout) {
    // set 0 有 4 个绑定（M17.4 权重层）：单纹理路径把 binding 0..3 都写成自身，
    // 保证任何管线布局下的描述符集完整；分层绘制由渲染器另行分配组合集。
    VkDescriptorImageInfo imageInfo[4]{};
    VkWriteDescriptorSet writes[4]{};
    for (u32 i = 0; i < 4; ++i) {
        imageInfo[i].sampler = m_Sampler;
        imageInfo[i].imageView = view;
        imageInfo[i].imageLayout = layout;
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = m_DescriptorSet;
        writes[i].dstBinding = i;
        writes[i].dstArrayElement = 0;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &imageInfo[i];
    }
    vkUpdateDescriptorSets(m_Context->Device(), 4, writes, 0, nullptr);
}

bool VKTexture::Upload(const Image& image) {
    if (!IsValid() || m_Context == nullptr) {
        GS_LOG_ERROR("VKTexture::Upload: 纹理无效（创建失败过）");
        return false;
    }
    if (m_Empty) {
        GS_LOG_ERROR("VKTexture::Upload: 空纹理（CreateEmptyTexture）不支持上传像素");
        return false;
    }
    // 与 GL 版一致的拒绝规则：这两种情况不碰 GPU，旧内容必然还在。
    if (image.Empty()) {
        GS_LOG_ERROR("VKTexture::Upload: Image 为空，保留旧内容");
        return false;
    }
    if (image.channels != 4) {
        GS_LOG_ERROR("VKTexture::Upload: 需要 RGBA 图像，实际 {} 通道（请用 LoadImage 默认参数）",
                     image.channels);
        return false;
    }
    if (image.pixels.size() <
        static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 4u) {
        GS_LOG_ERROR("VKTexture::Upload: 像素数据不足，保留旧内容");
        return false;
    }

    // 旧纹理可能仍在上一帧（最多领先一帧）的 GPU 工作里被采样，或描述符集仍被在飞命令引用：
    // 先把 GPU 清空，再做原地覆盖 / 描述符集更新（热重载是低频操作，等待可接受）。
    if (!m_Context->WaitIdle()) {
        GS_LOG_ERROR("VKTexture::Upload: 等待设备空闲失败，保留旧内容");
        return false;
    }

    const int oldWidth = m_Width;
    const int oldHeight = m_Height;

    if (image.width == m_Width && image.height == m_Height) {
        // 尺寸不变：图像句柄与描述符集都不动，只是内容覆盖。
        if (!RecordUpload(image, m_Image, m_MipLevels, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) {
            GS_LOG_ERROR("VKTexture::Upload 失败（{}x{}）", image.width, image.height);
            return false;
        }
        GS_LOG_INFO("纹理内容已原地更新 {}x{}", m_Width, m_Height);
        return true;
    }

    // 尺寸变化：先完整建好并上传新图像，成功后才切换——失败则保留旧图像与旧内容。
    ImageResource next;
    if (!CreateImageResource(image.width, image.height, &next)) {
        return false;
    }
    const int nextMipLevels = m_Mipmap ? CalculateMipLevels(image.width, image.height) : 1;
    if (!RecordUpload(image, next.image, nextMipLevels, VK_IMAGE_LAYOUT_UNDEFINED)) {
        DeferDestroyResource(next);
        return false;
    }

    // 同一个描述符集对象：原地改指向新视图，上层持有的 ITexture* / shared_ptr 继续有效。
    WriteDescriptor(next.view, m_SampleLayout);
    const ImageResource old{m_Image, m_Allocation, m_ImageView};
    DeferDestroyResource(old);

    m_Image = next.image;
    m_Allocation = next.allocation;
    m_ImageView = next.view;
    m_Width = image.width;
    m_Height = image.height;
    m_MipLevels = nextMipLevels;

    GS_LOG_INFO("纹理尺寸变化 {}x{} → {}x{}（图像与视图已重建，描述符集原地更新）", oldWidth,
                oldHeight, m_Width, m_Height);
    return true;
}

void VKTexture::DeferDestroyResource(const ImageResource& resource) {
    if (m_Context == nullptr) {
        return;
    }
    const VkDevice device = m_Context->Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    if (resource.image == VK_NULL_HANDLE && resource.view == VK_NULL_HANDLE) {
        return;
    }
    const VmaAllocator allocator = m_Context->Allocator();
    const VkImage image = resource.image;
    const VmaAllocation allocation = resource.allocation;
    const VkImageView view = resource.view;
    m_Context->DeferDestroy([device, allocator, image, allocation, view]() {
        if (view != VK_NULL_HANDLE) {
            vkDestroyImageView(device, view, nullptr);
        }
        if (image != VK_NULL_HANDLE) {
            vmaDestroyImage(allocator, image, allocation);
        }
    });
}

std::shared_ptr<ITexture> CreateTexture(VKContext& context, const Image& image,
                                        const TextureDesc& desc) {
    auto texture = std::make_shared<VKTexture>(context, image, desc);
    if (!texture->IsValid()) {
        return nullptr;
    }
    return texture;
}

std::shared_ptr<ITexture> CreateEmptyTexture(VKContext& context, int width, int height,
                                             const TextureDesc& desc) {
    auto texture = std::make_shared<VKTexture>(context, width, height, desc);
    if (!texture->IsValid()) {
        return nullptr;
    }
    return texture;
}

} // namespace vk
} // namespace gs
