#pragma once

// Vulkan uniform 块缓冲（M15.0）：
//   - Dynamic：每帧槽一份 HOST_VISIBLE 映射缓冲 + 一个描述符集（set 1 binding 0）；
//     SetData 在帧录制期写当前槽，帧外写全部槽（与 VKVertexBuffer 的动态槽语义一致）；
//   - Static：单份 host-visible 缓冲（数据量小，简化实现；同样分配一个描述符集）。
//
// 只属于 render/backend/vk/；上层通过 IUniformBuffer 使用。

#include <memory>

#include "render/UniformBuffer.h"
#include "render/backend/vk/VKCommon.h"

namespace gs {
namespace vk {

class VKContext;

class VKUniformBuffer final : public IUniformBuffer {
public:
    VKUniformBuffer(VKContext& context, u32 sizeBytes, BufferUsage usage);
    ~VKUniformBuffer() override;

    VKUniformBuffer(const VKUniformBuffer&) = delete;
    VKUniformBuffer& operator=(const VKUniformBuffer&) = delete;

    void SetData(const void* data, std::size_t sizeBytes) override;
    void Bind(u32 binding) const override;

    [[nodiscard]] u32 Size() const noexcept override { return m_Size; }
    [[nodiscard]] bool IsValid() const noexcept override;
    [[nodiscard]] u64 NativeDescriptorSet() const noexcept override;
    [[nodiscard]] bool ReadBack(void* out, u32 sizeBytes) const override;

private:
    struct Slot {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    };

    VKContext* m_Context = nullptr;
    u32 m_Size = 0;
    bool m_Static = false;
    Slot m_Slots[kFramesInFlight]{};
};

[[nodiscard]] std::shared_ptr<VKUniformBuffer> CreateUniformBuffer(VKContext& context,
                                                                   u32 sizeBytes,
                                                                   BufferUsage usage);

} // namespace vk
} // namespace gs
