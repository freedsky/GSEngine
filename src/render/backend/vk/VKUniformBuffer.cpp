#include "render/backend/vk/VKUniformBuffer.h"

#include <cstdint>
#include <cstring>
#include <utility>

#include "core/Log.h"

namespace gs {
namespace vk {

VKUniformBuffer::VKUniformBuffer(VKContext& context, u32 sizeBytes, BufferUsage usage)
    : m_Context(&context), m_Size(sizeBytes), m_Static(usage == BufferUsage::Static) {
    if (sizeBytes == 0 || !context.IsValid() || context.Device() == VK_NULL_HANDLE ||
        context.Allocator() == VK_NULL_HANDLE || context.UniformSetLayout() == VK_NULL_HANDLE) {
        GS_LOG_ERROR("VKUniformBuffer: 上下文/布局未就绪或大小非法（{} 字节）", sizeBytes);
        return;
    }
    const VkDevice device = context.Device();
    const VmaAllocator allocator = context.Allocator();
    const u32 slotCount = m_Static ? 1 : kFramesInFlight;
    for (u32 i = 0; i < slotCount; ++i) {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = sizeBytes;
        bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                          VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VmaAllocationInfo info{};
        if (!GS_VK_CHECK(vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &m_Slots[i].buffer,
                                         &m_Slots[i].allocation, &info),
                         "vmaCreateBuffer(UBO)")) {
            // 回收已建槽（析构里统一走延迟删除）。
            return;
        }
        if (info.pMappedData == nullptr) {
            GS_LOG_ERROR("VKUniformBuffer: 映射失败（pMappedData 为空）");
            return;
        }
        m_Slots[i].mapped = info.pMappedData;
        std::memset(m_Slots[i].mapped, 0, sizeBytes);

        m_Slots[i].descriptorSet = context.AllocateUniformDescriptorSet();
        if (m_Slots[i].descriptorSet == VK_NULL_HANDLE) {
            return;
        }
        VkDescriptorBufferInfo bufferDescriptor{};
        bufferDescriptor.buffer = m_Slots[i].buffer;
        bufferDescriptor.offset = 0;
        bufferDescriptor.range = sizeBytes;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_Slots[i].descriptorSet;
        write.dstBinding = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.descriptorCount = 1;
        write.pBufferInfo = &bufferDescriptor;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
}

VKUniformBuffer::~VKUniformBuffer() {
    if (m_Context == nullptr) {
        return;
    }
    const VkDevice device = m_Context->Device();
    const VmaAllocator allocator = m_Context->Allocator();
    if (device != VK_NULL_HANDLE) {
        for (Slot& slot : m_Slots) {
            if (slot.descriptorSet != VK_NULL_HANDLE) {
                // 描述符集可能仍被已提交但尚未完成的命令缓冲引用（退出时编辑器先于
                // 后端 Shutdown 销毁渲染器，此时还没有 vkDeviceWaitIdle）。走延迟销毁队列，
                // 等对应帧槽 fence 或 VKContext::Shutdown 的 vkDeviceWaitIdle 之后再释放，
                // 否则校验层会报 VUID-vkFreeDescriptorSets-pDescriptorSets-00309。
                VKContext* context = m_Context;
                const VkDescriptorSet set = slot.descriptorSet;
                m_Context->DeferDestroy([context, set]() {
                    context->FreeUniformDescriptorSet(set);
                });
                slot.descriptorSet = VK_NULL_HANDLE;
            }
            if (slot.buffer != VK_NULL_HANDLE) {
                const VkBuffer buffer = slot.buffer;
                const VmaAllocation allocation = slot.allocation;
                m_Context->DeferDestroy([allocator, buffer, allocation]() {
                    vmaDestroyBuffer(allocator, buffer, allocation);
                });
            }
            slot.buffer = VK_NULL_HANDLE;
            slot.allocation = VK_NULL_HANDLE;
            slot.mapped = nullptr;
        }
    }
    m_Context = nullptr;
}

void VKUniformBuffer::SetData(const void* data, std::size_t sizeBytes) {
    if (data == nullptr || sizeBytes == 0 || m_Context == nullptr) {
        return;
    }
    if (sizeBytes > m_Size) {
        GS_LOG_WARN("VKUniformBuffer: SetData 大小 {} 超过容量 {}，已忽略", sizeBytes, m_Size);
        return;
    }
    const VmaAllocator allocator = m_Context->Allocator();
    auto writeSlot = [&](u32 slot) {
        if (slot >= kFramesInFlight || m_Slots[slot].mapped == nullptr) {
            return;
        }
        std::memcpy(m_Slots[slot].mapped, data, sizeBytes);
        vmaFlushAllocation(allocator, m_Slots[slot].allocation, 0, sizeBytes);
    };
    if (m_Static) {
        writeSlot(0);
        return;
    }
    if (m_Context->IsRecording()) {
        writeSlot(m_Context->FrameSlotIndex());
    } else {
        for (u32 slot = 0; slot < kFramesInFlight; ++slot) {
            writeSlot(slot);
        }
    }
}

void VKUniformBuffer::Bind(u32 binding) const {
    // Vulkan：描述符集绑定由渲染器完成（set 1），这里无事可做。
    (void)binding;
}

bool VKUniformBuffer::IsValid() const noexcept {
    if (m_Context == nullptr) {
        return false;
    }
    const u32 slotCount = m_Static ? 1 : kFramesInFlight;
    for (u32 i = 0; i < slotCount; ++i) {
        if (m_Slots[i].buffer == VK_NULL_HANDLE || m_Slots[i].descriptorSet == VK_NULL_HANDLE ||
            m_Slots[i].mapped == nullptr) {
            return false;
        }
    }
    return true;
}

u64 VKUniformBuffer::NativeDescriptorSet() const noexcept {
    if (m_Context == nullptr) {
        return 0;
    }
    const u32 slot = (m_Static || !m_Context->IsRecording()) ? 0 : m_Context->FrameSlotIndex();
    return static_cast<u64>(reinterpret_cast<std::uintptr_t>(m_Slots[slot].descriptorSet));
}

bool VKUniformBuffer::ReadBack(void* out, u32 sizeBytes) const {
    if (!IsValid() || out == nullptr || sizeBytes == 0 || sizeBytes > m_Size ||
        m_Context == nullptr) {
        return false;
    }
    const u32 slot = (m_Static || !m_Context->IsRecording()) ? 0 : m_Context->FrameSlotIndex();
    if (m_Slots[slot].mapped == nullptr) {
        return false;
    }
    if (m_Context->Allocator() != VK_NULL_HANDLE) {
        vmaInvalidateAllocation(m_Context->Allocator(), m_Slots[slot].allocation, 0, sizeBytes);
    }
    std::memcpy(out, m_Slots[slot].mapped, sizeBytes);
    return true;
}

std::shared_ptr<VKUniformBuffer> CreateUniformBuffer(VKContext& context, u32 sizeBytes,
                                                     BufferUsage usage) {
    auto buffer = std::make_shared<VKUniformBuffer>(context, sizeBytes, usage);
    if (!buffer->IsValid()) {
        return nullptr;
    }
    return buffer;
}

} // namespace vk
} // namespace gs
