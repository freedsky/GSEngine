#pragma once

// Vulkan 顶点缓冲 / 索引缓冲 / 顶点数组。
//   - BufferUsage::Dynamic：按帧槽各持一份 HOST_VISIBLE 映射缓冲，SetData 直接 memcpy
//     （CPU 最多领先 GPU 一帧，当前槽的缓冲在上一次该槽 fence 等待后必然空闲）；
//   - BufferUsage::Static：设备本地显存缓冲，经 staging + 一次性提交拷贝并加
//     TRANSFER_WRITE → 顶点/索引读取 的缓冲内存屏障；
//   - VKVertexArray 只保存属性布局与缓冲引用，记录绘制用 FillDraw.../Draw 供渲染器使用。
//
// 只属于 render/backend/vk/；上层通过 Buffer.h 的接口使用。

#include <cstddef>
#include <memory>
#include <vector>

#include "render/Buffer.h"
#include "render/backend/vk/VKCommon.h"

namespace gs {
namespace vk {

class VKContext;

class VKVertexBuffer final : public IVertexBuffer {
public:
    VKVertexBuffer(VKContext& context, BufferUsage usage);
    ~VKVertexBuffer() override;

    VKVertexBuffer(const VKVertexBuffer&) = delete;
    VKVertexBuffer& operator=(const VKVertexBuffer&) = delete;

    void Bind() const override;
    void Unbind() const override;
    void SetData(const void* data, std::size_t sizeBytes) override;
    [[nodiscard]] std::size_t Size() const noexcept override;

    // 仅 Dynamic：把数据写到当前帧槽映射缓冲的任意字节偏移（多批绘制共用一份槽缓冲时用）。
    // 容量不足时扩容并保留同槽已有内容；帧内多次调用按偏移追加，换帧后由调用方自行把偏移归零。
    // 帧外调用（未录制）写入全部槽。失败返回 false（数据未写入）。
    [[nodiscard]] bool SetDataAt(std::size_t offset, const void* data, std::size_t sizeBytes);

    // 当前帧槽应使用的缓冲句柄（Dynamic 按槽轮换；Static 恒定）。未上传成功时为 VK_NULL_HANDLE。
    [[nodiscard]] VkBuffer CurrentBuffer() const noexcept;
    [[nodiscard]] bool IsValid() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

class VKIndexBuffer final : public IIndexBuffer {
public:
    VKIndexBuffer(VKContext& context, BufferUsage usage);
    ~VKIndexBuffer() override;

    VKIndexBuffer(const VKIndexBuffer&) = delete;
    VKIndexBuffer& operator=(const VKIndexBuffer&) = delete;

    void Bind() const override;
    void Unbind() const override;
    void SetData(const void* data, std::size_t count) override;
    [[nodiscard]] std::size_t Count() const noexcept override;

    [[nodiscard]] VkBuffer CurrentBuffer() const noexcept;
    [[nodiscard]] bool IsValid() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

// 顶点属性描述沿用公共 VertexAttribute（见 render/Buffer.h）；保留别名兼容内部引用。
using VKVertexAttribute = VertexAttribute;

class VKVertexArray final : public IVertexArray {
public:
    explicit VKVertexArray(VKContext& context);
    ~VKVertexArray() override = default;

    VKVertexArray(const VKVertexArray&) = delete;
    VKVertexArray& operator=(const VKVertexArray&) = delete;

    // Vulkan 的缓冲绑定发生在命令缓冲录制时，这两步不产生 GPU 状态。
    void Bind() const override;
    void Unbind() const override;

    void SetVertexBuffer(std::shared_ptr<IVertexBuffer> buffer) override;
    void SetIndexBuffer(std::shared_ptr<IIndexBuffer> buffer) override;
    void AddAttribute(u32 location, ShaderDataType type, bool normalized, u32 stride,
                      std::size_t offset) override;

    // 通用绘制入口：要求调用方已绑定管线并在当前帧命令缓冲里录制；
    // 绑定顶点/索引缓冲后以 firstIndex=0 绘制全部索引。VKRenderer2D 用自己的分批路径
    // （需要 firstIndex 偏移与描述符切换），不走这里。
    void Draw() const override;

    [[nodiscard]] std::shared_ptr<IVertexBuffer> VertexBuffer() const override {
        return m_VertexBuffer;
    }
    [[nodiscard]] std::shared_ptr<IIndexBuffer> IndexBuffer() const override {
        return m_IndexBuffer;
    }
    [[nodiscard]] const std::vector<VertexAttribute>& Attributes() const override {
        return m_Attributes;
    }

    // ---- 实例化（M11）----
    void SetInstanceBuffer(std::shared_ptr<IVertexBuffer> buffer) override;
    void AddInstanceAttribute(u32 location, ShaderDataType type, bool normalized, u32 stride,
                              std::size_t offset) override;
    // 绑定 binding 0（顶点）/ binding 1（实例）与索引缓冲，录制
    //   vkCmdDrawIndexed(count, instanceCount, 0, 0, firstInstance)。
    void DrawInstanced(u32 instanceCount, u32 firstInstance = 0) const override;

    [[nodiscard]] const std::vector<VertexAttribute>& InstanceAttributes() const noexcept {
        return m_InstanceAttributes;
    }
    [[nodiscard]] VkBuffer CurrentVertexBuffer() const noexcept;
    [[nodiscard]] VkBuffer CurrentIndexBuffer() const noexcept;
    [[nodiscard]] VkBuffer CurrentInstanceBuffer() const noexcept;
    [[nodiscard]] bool IsValid() const noexcept { return m_Context != nullptr; }

private:
    VKContext* m_Context = nullptr;
    std::shared_ptr<IVertexBuffer> m_VertexBuffer;
    std::shared_ptr<IIndexBuffer> m_IndexBuffer;
    std::shared_ptr<IVertexBuffer> m_InstanceBuffer;
    std::vector<VertexAttribute> m_Attributes;
    std::vector<VertexAttribute> m_InstanceAttributes;
};

[[nodiscard]] std::shared_ptr<VKVertexBuffer> CreateVertexBuffer(VKContext& context,
                                                                 BufferUsage usage);
[[nodiscard]] std::shared_ptr<VKIndexBuffer> CreateIndexBuffer(VKContext& context,
                                                               BufferUsage usage);
[[nodiscard]] std::shared_ptr<VKVertexArray> CreateVertexArray(VKContext& context);

} // namespace vk
} // namespace gs
