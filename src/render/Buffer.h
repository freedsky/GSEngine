#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "core/Types.h"

namespace gs {

// 顶点属性的逻辑类型。头文件不出现 GL_FLOAT —— 映射在 GLBuffer.cpp 里做。
enum class ShaderDataType : u8 {
    Float,
    Float2,
    Float3,
    Float4,
    Int,
    Int2,
    Int3,
    Int4,
    UByte4,   // 常用作压缩颜色，配合 normalized=true
};

[[nodiscard]] constexpr u32 ShaderDataTypeComponentCount(ShaderDataType type) noexcept {
    switch (type) {
        case ShaderDataType::Float:  return 1;
        case ShaderDataType::Float2: return 2;
        case ShaderDataType::Float3: return 3;
        case ShaderDataType::Float4: return 4;
        case ShaderDataType::Int:    return 1;
        case ShaderDataType::Int2:   return 2;
        case ShaderDataType::Int3:   return 3;
        case ShaderDataType::Int4:   return 4;
        case ShaderDataType::UByte4: return 4;
    }
    return 0;
}

[[nodiscard]] constexpr u32 ShaderDataTypeSize(ShaderDataType type) noexcept {
    switch (type) {
        case ShaderDataType::Float:  return 4;
        case ShaderDataType::Float2: return 8;
        case ShaderDataType::Float3: return 12;
        case ShaderDataType::Float4: return 16;
        case ShaderDataType::Int:    return 4;
        case ShaderDataType::Int2:   return 8;
        case ShaderDataType::Int3:   return 12;
        case ShaderDataType::Int4:   return 16;
        case ShaderDataType::UByte4: return 4;
    }
    return 0;
}

// 顶点/实例属性描述（与具体图形 API 无关，供渲染器构建实例化 VAO 变体与 Vulkan 管线输入）。
struct VertexAttribute {
    u32 location = 0;
    ShaderDataType type = ShaderDataType::Float;
    bool normalized = false;
    u32 stride = 0;
    std::size_t offset = 0;
};

enum class BufferUsage : u8 {
    Static,    // 上传一次，之后只读
    Dynamic,   // 每帧可能更新（M2 的批次会用到）
};

class IVertexBuffer {
public:
    virtual ~IVertexBuffer() = default;

    IVertexBuffer(const IVertexBuffer&) = delete;
    IVertexBuffer& operator=(const IVertexBuffer&) = delete;

    virtual void Bind() const = 0;
    virtual void Unbind() const = 0;

    // 上传整个缓冲。sizeBytes 是字节数；再次调用会重建存储。
    virtual void SetData(const void* data, std::size_t sizeBytes) = 0;

    [[nodiscard]] virtual std::size_t Size() const noexcept = 0;

protected:
    IVertexBuffer() = default;
};

class IIndexBuffer {
public:
    virtual ~IIndexBuffer() = default;

    IIndexBuffer(const IIndexBuffer&) = delete;
    IIndexBuffer& operator=(const IIndexBuffer&) = delete;

    virtual void Bind() const = 0;
    virtual void Unbind() const = 0;

    // 索引统一用 u32；count 是索引个数，不是字节数。
    virtual void SetData(const void* data, std::size_t count) = 0;

    [[nodiscard]] virtual std::size_t Count() const noexcept = 0;

protected:
    IIndexBuffer() = default;
};

class IVertexArray {
public:
    virtual ~IVertexArray() = default;

    IVertexArray(const IVertexArray&) = delete;
    IVertexArray& operator=(const IVertexArray&) = delete;

    virtual void Bind() const = 0;
    virtual void Unbind() const = 0;

    // 设置顶点缓冲后，后续 AddAttribute 都作用于它。
    virtual void SetVertexBuffer(std::shared_ptr<IVertexBuffer> buffer) = 0;
    virtual void SetIndexBuffer(std::shared_ptr<IIndexBuffer> buffer) = 0;

    // 描述一个顶点属性。stride/offset 由调用方按自己的 Vertex 结构计算：
    //   AddAttribute(0, ShaderDataType::Float3, false, sizeof(Vertex),
    //                offsetof(Vertex, position));
    // normalized 只对整型属性有意义（如 UByte4 颜色）。
    virtual void AddAttribute(u32 location, ShaderDataType type, bool normalized,
                              u32 stride, std::size_t offset) = 0;

    // 用索引缓冲画三角形列表。要求已 SetIndexBuffer。
    // M1.7 的四边形、M2 的精灵批处理都走这一条路径。
    virtual void Draw() const = 0;

    // ---- 布局只读查询（M11）----
    // 渲染器用它为某个 Mesh 构建"带实例属性的 VAO 变体"（不污染 Mesh 自带的 VAO），
    // 并把顶点/实例属性翻译成 Vulkan 管线输入描述。
    [[nodiscard]] virtual std::shared_ptr<IVertexBuffer> VertexBuffer() const = 0;
    [[nodiscard]] virtual std::shared_ptr<IIndexBuffer> IndexBuffer() const = 0;
    [[nodiscard]] virtual const std::vector<VertexAttribute>& Attributes() const = 0;

    // ---- 实例化绘制（M11，自动合批用）----
    // 实例缓冲是一个 Dynamic IVertexBuffer（布局由 AddInstanceAttribute 描述，
    // 属性步进频率为每实例一次：GL 用 glVertexAttribDivisor(…,1)，
    // Vulkan 用 binding 1 的 VK_VERTEX_INPUT_RATE_INSTANCE）。
    // SetInstanceBuffer 只记录引用；GL 在 DrawInstanced 时按 firstInstance 重设属性指针
    // （GL 3.3 Core 无 glDrawElementsInstancedBaseInstance），Vulkan 用 vkCmdDrawIndexed 的
    // firstInstance 参数。firstInstance 是实例下标（不是字节偏移）。
    virtual void SetInstanceBuffer(std::shared_ptr<IVertexBuffer> buffer) = 0;
    virtual void AddInstanceAttribute(u32 location, ShaderDataType type, bool normalized,
                                      u32 stride, std::size_t offset) = 0;
    virtual void DrawInstanced(u32 instanceCount, u32 firstInstance = 0) const = 0;

protected:
    IVertexArray() = default;
};

[[nodiscard]] std::shared_ptr<IVertexBuffer> CreateVertexBuffer(
    BufferUsage usage = BufferUsage::Static);
[[nodiscard]] std::shared_ptr<IIndexBuffer> CreateIndexBuffer(
    BufferUsage usage = BufferUsage::Static);
[[nodiscard]] std::shared_ptr<IVertexArray> CreateVertexArray();

} // namespace gs
