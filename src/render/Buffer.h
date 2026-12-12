#pragma once

#include <cstddef>
#include <memory>

#include "core/Types.h"

namespace eva {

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

protected:
    IVertexArray() = default;
};

[[nodiscard]] std::shared_ptr<IVertexBuffer> CreateVertexBuffer(
    BufferUsage usage = BufferUsage::Static);
[[nodiscard]] std::shared_ptr<IIndexBuffer> CreateIndexBuffer(
    BufferUsage usage = BufferUsage::Static);
[[nodiscard]] std::shared_ptr<IVertexArray> CreateVertexArray();

} // namespace eva
