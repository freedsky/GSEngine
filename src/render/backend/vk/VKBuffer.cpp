#include "render/backend/vk/VKBuffer.h"

#include "core/Log.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>

namespace gs {
namespace vk {

// ---- 缓冲存储（顶点 / 索引共用的实现）----
//
// 放在 .cpp 里用 pimpl，头文件不必暴露动态缓冲的逐槽状态。
struct VKBufferImpl {
    VKContext* context = nullptr;
    BufferUsage usage = BufferUsage::Static;
    VkBufferUsageFlags usageFlags = 0;

    std::size_t byteSize = 0;
    bool ready = false;

    // Static：单一设备本地缓冲
    VkBuffer staticBuffer = VK_NULL_HANDLE;
    VmaAllocation staticAllocation = VK_NULL_HANDLE;

    // Dynamic：每帧槽各一份 host-visible 映射缓冲
    VkBuffer slotBuffers[kFramesInFlight]{};
    VmaAllocation slotAllocations[kFramesInFlight]{};
    void* slotMapped[kFramesInFlight]{};
    std::size_t slotCapacity[kFramesInFlight]{};

    VKBufferImpl(VKContext& ctx, BufferUsage u, VkBufferUsageFlags flags)
        : context(&ctx), usage(u), usageFlags(flags) {
        ready = ctx.IsValid() && ctx.Device() != VK_NULL_HANDLE &&
                ctx.Allocator() != VK_NULL_HANDLE;
        if (!ready) {
            GS_LOG_ERROR("Vulkan 缓冲: 上下文未就绪，无法创建缓冲");
        }
    }

    ~VKBufferImpl() {
        if (context == nullptr) {
            return;
        }
        const VkDevice device = context->Device();
        if (device == VK_NULL_HANDLE) {
            return;
        }
        const VmaAllocator allocator = context->Allocator();
        // 所有缓冲统一走延迟删除：刚录制完的帧可能正在 GPU 上读取它们。
        for (u32 i = 0; i < kFramesInFlight; ++i) {
            if (slotBuffers[i] != VK_NULL_HANDLE) {
                const VkBuffer buffer = slotBuffers[i];
                const VmaAllocation allocation = slotAllocations[i];
                context->DeferDestroy([allocator, buffer, allocation]() {
                    vmaDestroyBuffer(allocator, buffer, allocation);
                });
                slotBuffers[i] = VK_NULL_HANDLE;
                slotAllocations[i] = VK_NULL_HANDLE;
                slotMapped[i] = nullptr;
                slotCapacity[i] = 0;
            }
        }
        if (staticBuffer != VK_NULL_HANDLE) {
            const VkBuffer buffer = staticBuffer;
            const VmaAllocation allocation = staticAllocation;
            context->DeferDestroy(
                [allocator, buffer, allocation]() { vmaDestroyBuffer(allocator, buffer, allocation); });
            staticBuffer = VK_NULL_HANDLE;
            staticAllocation = VK_NULL_HANDLE;
        }
        context = nullptr;
    }

    void DeferDestroyBuffer(VkBuffer buffer, VmaAllocation allocation) {
        if (buffer == VK_NULL_HANDLE || context == nullptr) {
            return;
        }
        const VmaAllocator allocator = context->Allocator();
        context->DeferDestroy(
            [allocator, buffer, allocation]() { vmaDestroyBuffer(allocator, buffer, allocation); });
    }

    bool WriteDynamicSlotRange(u32 slot, std::size_t offset, const void* data, std::size_t sizeBytes) {
        if (slot >= kFramesInFlight) {
            return false;
        }
        if (offset > static_cast<std::size_t>(-1) - sizeBytes) {
            GS_LOG_ERROR("Vulkan 动态缓冲: 写入区间溢出（offset {} + size {}）", offset, sizeBytes);
            return false;
        }
        const std::size_t required = offset + sizeBytes;
        if (slotCapacity[slot] < required) {
            const VmaAllocator allocator = context->Allocator();
            const std::size_t grown = slotCapacity[slot] * 2;
            const std::size_t capacity = std::max(required, grown);

            VkBufferCreateInfo bufferInfo{};
            bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bufferInfo.size = static_cast<VkDeviceSize>(capacity);
            bufferInfo.usage = usageFlags;
            bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

            VmaAllocationCreateInfo allocInfo{};
            allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
            allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                              VMA_ALLOCATION_CREATE_MAPPED_BIT;

            VkBuffer newBuffer = VK_NULL_HANDLE;
            VmaAllocation newAllocation = VK_NULL_HANDLE;
            VmaAllocationInfo info{};
            if (!GS_VK_CHECK(vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &newBuffer,
                                             &newAllocation, &info),
                             "vmaCreateBuffer(动态缓冲)")) {
                return false;
            }
            if (info.pMappedData == nullptr) {
                GS_LOG_ERROR("Vulkan: 动态缓冲映射失败（pMappedData 为空）");
                vmaDestroyBuffer(allocator, newBuffer, newAllocation);
                return false;
            }
            // 同一帧里的先头批次已经录制了引用旧缓冲的绘制命令：
            // 旧缓冲必须保留内容直到延迟删除执行，且新缓冲要带上旧内容（同帧后续批次追加在后面）。
            if (slotBuffers[slot] != VK_NULL_HANDLE && slotMapped[slot] != nullptr &&
                slotCapacity[slot] > 0) {
                std::memcpy(info.pMappedData, slotMapped[slot],
                            std::min(slotCapacity[slot], capacity));
            }
            DeferDestroyBuffer(slotBuffers[slot], slotAllocations[slot]);
            slotBuffers[slot] = newBuffer;
            slotAllocations[slot] = newAllocation;
            slotMapped[slot] = info.pMappedData;
            slotCapacity[slot] = capacity;
        }
        std::memcpy(static_cast<std::uint8_t*>(slotMapped[slot]) + offset, data, sizeBytes);
        vmaFlushAllocation(context->Allocator(), slotAllocations[slot], offset, sizeBytes);
        return true;
    }

    bool WriteDynamicSlot(u32 slot, const void* data, std::size_t sizeBytes) {
        return WriteDynamicSlotRange(slot, 0, data, sizeBytes);
    }

    bool UploadStatic(const void* data, std::size_t sizeBytes) {
        const VmaAllocator allocator = context->Allocator();

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = sizeBytes;
        bufferInfo.usage = usageFlags | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

        VkBuffer newBuffer = VK_NULL_HANDLE;
        VmaAllocation newAllocation = VK_NULL_HANDLE;
        if (!GS_VK_CHECK(vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &newBuffer,
                                         &newAllocation, nullptr),
                         "vmaCreateBuffer(静态缓冲)")) {
            return false;
        }

        VkBufferCreateInfo stagingInfo{};
        stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingInfo.size = sizeBytes;
        stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo stagingAllocInfo{};
        stagingAllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        stagingAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                 VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VkBuffer staging = VK_NULL_HANDLE;
        VmaAllocation stagingAllocation = VK_NULL_HANDLE;
        VmaAllocationInfo stagingAllocationInfo{};
        if (!GS_VK_CHECK(vmaCreateBuffer(allocator, &stagingInfo, &stagingAllocInfo, &staging,
                                         &stagingAllocation, &stagingAllocationInfo),
                         "vmaCreateBuffer(静态缓冲 staging)")) {
            vmaDestroyBuffer(allocator, newBuffer, newAllocation);
            return false;
        }
        if (stagingAllocationInfo.pMappedData == nullptr) {
            GS_LOG_ERROR("Vulkan: 静态缓冲 staging 映射失败（pMappedData 为空）");
            vmaDestroyBuffer(allocator, staging, stagingAllocation);
            vmaDestroyBuffer(allocator, newBuffer, newAllocation);
            return false;
        }
        std::memcpy(stagingAllocationInfo.pMappedData, data, sizeBytes);
        vmaFlushAllocation(allocator, stagingAllocation, 0, sizeBytes);

        const bool copied = context->ImmediateSubmit([&](VkCommandBuffer cmd) -> bool {
            VkBufferCopy copy{};
            copy.srcOffset = 0;
            copy.dstOffset = 0;
            copy.size = sizeBytes;
            vkCmdCopyBuffer(cmd, staging, newBuffer, 1, &copy);

            // 传输写 → 后续帧顶点/索引读取的显式内存依赖（同时覆盖跨提交的可见性）。
            const VkAccessFlags dstAccess =
                (usageFlags & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) != 0
                    ? VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT
                    : VK_ACCESS_INDEX_READ_BIT;
            VkBufferMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = dstAccess;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer = newBuffer;
            barrier.offset = 0;
            barrier.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 0, nullptr, 1, &barrier, 0,
                                 nullptr);
            return true;
        });

        vmaDestroyBuffer(allocator, staging, stagingAllocation);
        if (!copied) {
            vmaDestroyBuffer(allocator, newBuffer, newAllocation);
            GS_LOG_ERROR("Vulkan: 静态缓冲上传失败（{} 字节）", sizeBytes);
            return false;
        }

        DeferDestroyBuffer(staticBuffer, staticAllocation);
        staticBuffer = newBuffer;
        staticAllocation = newAllocation;
        return true;
    }

    void SetData(const void* data, std::size_t sizeBytes) {
        if (!ready) {
            return;
        }
        if (sizeBytes == 0) {
            byteSize = 0;
            return;
        }
        if (data == nullptr) {
            GS_LOG_WARN("Vulkan 缓冲 SetData: 数据指针为空，忽略");
            return;
        }
        if (usage == BufferUsage::Dynamic) {
            // 帧内调用（每帧 VBO 上传）写当前槽；帧外调用（初始化）写全部槽，
            // 保证之后任意帧槽读取到的都是同一份数据。
            if (context->IsRecording()) {
                if (!WriteDynamicSlot(context->FrameSlotIndex(), data, sizeBytes)) {
                    return;
                }
            } else {
                for (u32 slot = 0; slot < kFramesInFlight; ++slot) {
                    if (!WriteDynamicSlot(slot, data, sizeBytes)) {
                        return;
                    }
                }
            }
        } else {
            if (!UploadStatic(data, sizeBytes)) {
                return;   // 失败保留旧缓冲与旧大小
            }
        }
        byteSize = sizeBytes;
    }

    // 仅 Dynamic：按偏移写到当前槽（帧内）或全部槽（帧外）；不改变 byteSize。
    bool SetDataAt(std::size_t offset, const void* data, std::size_t sizeBytes) {
        if (!ready) {
            return false;
        }
        if (sizeBytes == 0) {
            return true;
        }
        if (data == nullptr) {
            GS_LOG_WARN("Vulkan 缓冲 SetDataAt: 数据指针为空，忽略");
            return false;
        }
        if (usage != BufferUsage::Dynamic) {
            GS_LOG_WARN("Vulkan 缓冲 SetDataAt: 仅 Dynamic 缓冲支持按偏移写入，已忽略");
            return false;
        }
        if (context->IsRecording()) {
            return WriteDynamicSlotRange(context->FrameSlotIndex(), offset, data, sizeBytes);
        }
        bool ok = true;
        for (u32 slot = 0; slot < kFramesInFlight; ++slot) {
            if (!WriteDynamicSlotRange(slot, offset, data, sizeBytes)) {
                ok = false;
            }
        }
        return ok;
    }

    VkBuffer CurrentBuffer() const noexcept {
        if (!ready) {
            return VK_NULL_HANDLE;
        }
        if (usage == BufferUsage::Dynamic) {
            const u32 slot = context->FrameSlotIndex();
            return slot < kFramesInFlight ? slotBuffers[slot] : VK_NULL_HANDLE;
        }
        return staticBuffer;
    }
};

// ---- VKVertexBuffer ----

struct VKVertexBuffer::Impl : VKBufferImpl {
    Impl(VKContext& context, BufferUsage usage)
        : VKBufferImpl(context, usage, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) {}
};

VKVertexBuffer::VKVertexBuffer(VKContext& context, BufferUsage usage)
    : m_Impl(std::make_unique<Impl>(context, usage)) {}

VKVertexBuffer::~VKVertexBuffer() = default;

void VKVertexBuffer::Bind() const {
    // Vulkan 的顶点缓冲绑定在命令缓冲录制时进行（见 VKRenderer2D / VKVertexArray::Draw）。
}

void VKVertexBuffer::Unbind() const {}

void VKVertexBuffer::SetData(const void* data, std::size_t sizeBytes) {
    m_Impl->SetData(data, sizeBytes);
}

std::size_t VKVertexBuffer::Size() const noexcept {
    return m_Impl->byteSize;
}

bool VKVertexBuffer::SetDataAt(std::size_t offset, const void* data, std::size_t sizeBytes) {
    return m_Impl->SetDataAt(offset, data, sizeBytes);
}

VkBuffer VKVertexBuffer::CurrentBuffer() const noexcept {
    return m_Impl->CurrentBuffer();
}

bool VKVertexBuffer::IsValid() const noexcept {
    return m_Impl->ready;
}

// ---- VKIndexBuffer ----

struct VKIndexBuffer::Impl : VKBufferImpl {
    std::size_t count = 0;

    Impl(VKContext& context, BufferUsage usage)
        : VKBufferImpl(context, usage, VK_BUFFER_USAGE_INDEX_BUFFER_BIT) {}

    void SetData(const void* data, std::size_t indexCount) {
        if (indexCount > (static_cast<std::size_t>(-1) / sizeof(u32))) {
            GS_LOG_ERROR("Vulkan 索引缓冲: 索引数量 {} 溢出", indexCount);
            return;
        }
        VKBufferImpl::SetData(data, indexCount * sizeof(u32));
        // 上传失败时 base 保留旧 byteSize，Count() 继续与旧数据一致。
        count = byteSize / sizeof(u32);
    }
};

VKIndexBuffer::VKIndexBuffer(VKContext& context, BufferUsage usage)
    : m_Impl(std::make_unique<Impl>(context, usage)) {}

VKIndexBuffer::~VKIndexBuffer() = default;

void VKIndexBuffer::Bind() const {}

void VKIndexBuffer::Unbind() const {}

void VKIndexBuffer::SetData(const void* data, std::size_t count) {
    m_Impl->SetData(data, count);
}

std::size_t VKIndexBuffer::Count() const noexcept {
    return m_Impl->count;
}

VkBuffer VKIndexBuffer::CurrentBuffer() const noexcept {
    return m_Impl->CurrentBuffer();
}

bool VKIndexBuffer::IsValid() const noexcept {
    return m_Impl->ready;
}

// ---- VKVertexArray ----

VKVertexArray::VKVertexArray(VKContext& context) : m_Context(&context) {}

void VKVertexArray::Bind() const {}

void VKVertexArray::Unbind() const {}

void VKVertexArray::SetVertexBuffer(std::shared_ptr<IVertexBuffer> buffer) {
    if (!buffer) {
        GS_LOG_WARN("VertexArray::SetVertexBuffer: 空指针");
        return;
    }
    m_VertexBuffer = std::move(buffer);
}

void VKVertexArray::SetIndexBuffer(std::shared_ptr<IIndexBuffer> buffer) {
    if (!buffer) {
        GS_LOG_WARN("VertexArray::SetIndexBuffer: 空指针");
        return;
    }
    m_IndexBuffer = std::move(buffer);
}

void VKVertexArray::AddAttribute(u32 location, ShaderDataType type, bool normalized, u32 stride,
                                 std::size_t offset) {
    if (!m_VertexBuffer) {
        GS_LOG_ERROR("VertexArray::AddAttribute: 尚未设置顶点缓冲");
        return;
    }
    m_Attributes.push_back(VertexAttribute{location, type, normalized, stride, offset});
}

void VKVertexArray::SetInstanceBuffer(std::shared_ptr<IVertexBuffer> buffer) {
    if (!buffer) {
        GS_LOG_WARN("VertexArray::SetInstanceBuffer: 空指针");
        return;
    }
    m_InstanceBuffer = std::move(buffer);
}

void VKVertexArray::AddInstanceAttribute(u32 location, ShaderDataType type, bool normalized,
                                         u32 stride, std::size_t offset) {
    if (!m_InstanceBuffer) {
        GS_LOG_ERROR("VertexArray::AddInstanceAttribute: 尚未设置实例缓冲");
        return;
    }
    m_InstanceAttributes.push_back(VertexAttribute{location, type, normalized, stride, offset});
}

VkBuffer VKVertexArray::CurrentVertexBuffer() const noexcept {
    const auto* buffer = dynamic_cast<const VKVertexBuffer*>(m_VertexBuffer.get());
    return buffer != nullptr ? buffer->CurrentBuffer() : VK_NULL_HANDLE;
}

VkBuffer VKVertexArray::CurrentIndexBuffer() const noexcept {
    const auto* buffer = dynamic_cast<const VKIndexBuffer*>(m_IndexBuffer.get());
    return buffer != nullptr ? buffer->CurrentBuffer() : VK_NULL_HANDLE;
}

VkBuffer VKVertexArray::CurrentInstanceBuffer() const noexcept {
    const auto* buffer = dynamic_cast<const VKVertexBuffer*>(m_InstanceBuffer.get());
    return buffer != nullptr ? buffer->CurrentBuffer() : VK_NULL_HANDLE;
}

void VKVertexArray::Draw() const {
    if (m_Context == nullptr) {
        return;
    }
    const u32 count = static_cast<u32>(m_IndexBuffer != nullptr ? m_IndexBuffer->Count() : 0);
    if (count == 0) {
        GS_LOG_WARN("VertexArray::Draw: 没有索引缓冲或索引为空");
        return;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return;   // 帧外/尚未开始录制：无命令缓冲可写
    }
    const VkBuffer vertexBuffer = CurrentVertexBuffer();
    const VkBuffer indexBuffer = CurrentIndexBuffer();
    if (vertexBuffer == VK_NULL_HANDLE || indexBuffer == VK_NULL_HANDLE) {
        return;   // 数据尚未上传
    }
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &offset);
    vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, count, 1, 0, 0, 0);
}

void VKVertexArray::DrawInstanced(u32 instanceCount, u32 firstInstance) const {
    if (m_Context == nullptr || instanceCount == 0) {
        return;
    }
    const u32 count = static_cast<u32>(m_IndexBuffer != nullptr ? m_IndexBuffer->Count() : 0);
    if (count == 0) {
        GS_LOG_WARN("VertexArray::DrawInstanced: 没有索引缓冲或索引为空");
        return;
    }
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return;
    }
    const VkBuffer vertexBuffer = CurrentVertexBuffer();
    const VkBuffer instanceBuffer = CurrentInstanceBuffer();
    const VkBuffer indexBuffer = CurrentIndexBuffer();
    if (vertexBuffer == VK_NULL_HANDLE || instanceBuffer == VK_NULL_HANDLE ||
        indexBuffer == VK_NULL_HANDLE || m_InstanceAttributes.empty()) {
        return;   // 数据尚未上传 / 未配置实例属性
    }
    const VkDeviceSize offsets[2] = {0, 0};
    const VkBuffer buffers[2] = {vertexBuffer, instanceBuffer};
    vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
    vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, count, instanceCount, 0, 0, firstInstance);
}

std::shared_ptr<VKVertexBuffer> CreateVertexBuffer(VKContext& context, BufferUsage usage) {
    auto buffer = std::make_shared<VKVertexBuffer>(context, usage);
    return buffer->IsValid() ? buffer : nullptr;
}

std::shared_ptr<VKIndexBuffer> CreateIndexBuffer(VKContext& context, BufferUsage usage) {
    auto buffer = std::make_shared<VKIndexBuffer>(context, usage);
    return buffer->IsValid() ? buffer : nullptr;
}

std::shared_ptr<VKVertexArray> CreateVertexArray(VKContext& context) {
    auto array = std::make_shared<VKVertexArray>(context);
    return array->IsValid() ? array : nullptr;
}

} // namespace vk
} // namespace gs
