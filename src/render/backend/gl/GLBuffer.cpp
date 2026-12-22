#include "render/Buffer.h"

#include "render/backend/gl/GLInternal.h"

#include "core/Log.h"

#include <glad/glad.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace gs {
namespace {

GLenum ToGLUsage(BufferUsage usage) noexcept {
    return usage == BufferUsage::Dynamic ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW;
}

GLenum ToGLType(ShaderDataType type) noexcept {
    switch (type) {
        case ShaderDataType::Float:
        case ShaderDataType::Float2:
        case ShaderDataType::Float3:
        case ShaderDataType::Float4:
            return GL_FLOAT;
        case ShaderDataType::Int:
        case ShaderDataType::Int2:
        case ShaderDataType::Int3:
        case ShaderDataType::Int4:
            return GL_INT;
        case ShaderDataType::UByte4:
            return GL_UNSIGNED_BYTE;
    }
    return GL_FLOAT;
}

// 只用于初始化阶段：把队列里的错误全部读出来并记录，避免静默失败。
void LogGLErrors(const char* operation) {
    GLenum error = GL_NO_ERROR;
    while ((error = glGetError()) != GL_NO_ERROR) {
        GS_LOG_ERROR("{}: GL 错误 0x{:04X}", operation, static_cast<unsigned>(error));
    }
}

class GLVertexBuffer final : public IVertexBuffer {
public:
    explicit GLVertexBuffer(BufferUsage usage) : m_Usage(ToGLUsage(usage)) {
        glGenBuffers(1, &m_Id);
        if (m_Id == 0) {
            GS_LOG_ERROR("glGenBuffers(vertex) 失败");
        }
    }

    ~GLVertexBuffer() override {
        if (m_Id != 0) {
            glDeleteBuffers(1, &m_Id);
            m_Id = 0;
        }
    }

    GLVertexBuffer(const GLVertexBuffer&) = delete;
    GLVertexBuffer& operator=(const GLVertexBuffer&) = delete;

    void Bind() const override { glBindBuffer(GL_ARRAY_BUFFER, m_Id); }
    void Unbind() const override { glBindBuffer(GL_ARRAY_BUFFER, 0); }

    void SetData(const void* data, std::size_t sizeBytes) override {
        Bind();
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeBytes), data, m_Usage);
        LogGLErrors("glBufferData(vertex)");
        m_Size = sizeBytes;
    }

    [[nodiscard]] std::size_t Size() const noexcept override { return m_Size; }
    [[nodiscard]] bool IsValid() const noexcept { return m_Id != 0; }

private:
    GLuint m_Id = 0;
    GLenum m_Usage = GL_STATIC_DRAW;
    std::size_t m_Size = 0;
};

class GLIndexBuffer final : public IIndexBuffer {
public:
    explicit GLIndexBuffer(BufferUsage usage) : m_Usage(ToGLUsage(usage)) {
        glGenBuffers(1, &m_Id);
        if (m_Id == 0) {
            GS_LOG_ERROR("glGenBuffers(index) 失败");
        }
    }

    ~GLIndexBuffer() override {
        if (m_Id != 0) {
            glDeleteBuffers(1, &m_Id);
            m_Id = 0;
        }
    }

    GLIndexBuffer(const GLIndexBuffer&) = delete;
    GLIndexBuffer& operator=(const GLIndexBuffer&) = delete;

    void Bind() const override { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_Id); }
    void Unbind() const override { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0); }

    void SetData(const void* data, std::size_t count) override {
        Bind();
        const std::size_t bytes = count * sizeof(u32);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(bytes), data, m_Usage);
        LogGLErrors("glBufferData(index)");
        m_Count = count;
    }

    [[nodiscard]] std::size_t Count() const noexcept override { return m_Count; }
    [[nodiscard]] bool IsValid() const noexcept { return m_Id != 0; }

private:
    GLuint m_Id = 0;
    GLenum m_Usage = GL_STATIC_DRAW;
    std::size_t m_Count = 0;
};

class GLVertexArray final : public IVertexArray {
public:
    GLVertexArray() {
        glGenVertexArrays(1, &m_Id);
        if (m_Id == 0) {
            GS_LOG_ERROR("glGenVertexArrays 失败");
        }
    }

    ~GLVertexArray() override {
        if (m_Id != 0) {
            glDeleteVertexArrays(1, &m_Id);
            m_Id = 0;
        }
    }

    GLVertexArray(const GLVertexArray&) = delete;
    GLVertexArray& operator=(const GLVertexArray&) = delete;

    void Bind() const override { glBindVertexArray(m_Id); }
    void Unbind() const override { glBindVertexArray(0); }

    void SetVertexBuffer(std::shared_ptr<IVertexBuffer> buffer) override {
        if (!buffer) {
            GS_LOG_WARN("VertexArray::SetVertexBuffer: 空指针");
            return;
        }
        Bind();
        buffer->Bind();   // 让后续 glVertexAttribPointer 记住这个 VBO
        m_VertexBuffer = std::move(buffer);
    }

    void SetIndexBuffer(std::shared_ptr<IIndexBuffer> buffer) override {
        if (!buffer) {
            GS_LOG_WARN("VertexArray::SetIndexBuffer: 空指针");
            return;
        }
        Bind();
        buffer->Bind();   // ELEMENT_ARRAY_BUFFER 的绑定是 VAO 状态的一部分
        m_IndexBuffer = std::move(buffer);
    }

    void AddAttribute(u32 location, ShaderDataType type, bool normalized,
                      u32 stride, std::size_t offset) override {
        if (!m_VertexBuffer) {
            GS_LOG_ERROR("VertexArray::AddAttribute: 尚未设置顶点缓冲");
            return;
        }

        Bind();
        m_VertexBuffer->Bind();   // 防御：确保属性记录到正确的 VBO 上

        glEnableVertexAttribArray(location);
        glVertexAttribPointer(
            location,
            static_cast<GLint>(ShaderDataTypeComponentCount(type)),
            ToGLType(type),
            static_cast<GLboolean>(normalized ? GL_TRUE : GL_FALSE),
            static_cast<GLsizei>(stride),
            reinterpret_cast<const void*>(offset));

        m_Attributes.push_back(VertexAttribute{location, type, normalized, stride, offset});
        LogGLErrors("glVertexAttribPointer");
    }

    void Draw() const override {
        if (m_IndexBuffer == nullptr || m_IndexBuffer->Count() == 0) {
            GS_LOG_WARN("VertexArray::Draw: 没有索引缓冲或索引为空");
            return;
        }

        Bind();
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(m_IndexBuffer->Count()),
                       GL_UNSIGNED_INT, nullptr);
        // Draw 每帧都会调用，这里不做 glGetError 轮询，避免拖慢主循环。
    }

    [[nodiscard]] std::shared_ptr<IVertexBuffer> VertexBuffer() const override {
        return m_VertexBuffer;
    }
    [[nodiscard]] std::shared_ptr<IIndexBuffer> IndexBuffer() const override {
        return m_IndexBuffer;
    }
    [[nodiscard]] const std::vector<VertexAttribute>& Attributes() const override {
        return m_Attributes;
    }

    void SetInstanceBuffer(std::shared_ptr<IVertexBuffer> buffer) override {
        if (!buffer) {
            GS_LOG_WARN("VertexArray::SetInstanceBuffer: 空指针");
            return;
        }
        m_InstanceBuffer = std::move(buffer);
    }

    void AddInstanceAttribute(u32 location, ShaderDataType type, bool normalized,
                              u32 stride, std::size_t offset) override {
        if (!m_InstanceBuffer) {
            GS_LOG_ERROR("VertexArray::AddInstanceAttribute: 尚未设置实例缓冲");
            return;
        }
        // divisor=1 是 VAO 状态：在这里一次性设好；指针偏移在每批 DrawInstanced 里按
        // firstInstance 重设（GL 3.3 无 baseInstance）。
        Bind();
        m_InstanceBuffer->Bind();
        glEnableVertexAttribArray(location);
        glVertexAttribDivisor(location, 1);
        glVertexAttribPointer(
            location,
            static_cast<GLint>(ShaderDataTypeComponentCount(type)),
            ToGLType(type),
            static_cast<GLboolean>(normalized ? GL_TRUE : GL_FALSE),
            static_cast<GLsizei>(stride),
            reinterpret_cast<const void*>(offset));
        LogGLErrors("glVertexAttribDivisor/glVertexAttribPointer(instance)");
        m_InstanceAttributes.push_back(VertexAttribute{location, type, normalized, stride, offset});
    }

    void DrawInstanced(u32 instanceCount, u32 firstInstance) const override {
        if (m_IndexBuffer == nullptr || m_IndexBuffer->Count() == 0) {
            GS_LOG_WARN("VertexArray::DrawInstanced: 没有索引缓冲或索引为空");
            return;
        }
        if (instanceCount == 0) {
            return;
        }
        if (!m_InstanceBuffer || m_InstanceAttributes.empty()) {
            GS_LOG_WARN("VertexArray::DrawInstanced: 缺少实例缓冲或实例属性，已忽略");
            return;
        }

        Bind();
        // GL 3.3 Core 没有 baseInstance：每批把实例属性指针整体偏移 firstInstance × stride。
        // 实例 VBO 在上传帧数据时已是当前 GL_ARRAY_BUFFER 绑定（防御起见这里再次绑定）。
        m_InstanceBuffer->Bind();
        for (const VertexAttribute& attribute : m_InstanceAttributes) {
            const std::uintptr_t base =
                static_cast<std::uintptr_t>(firstInstance) * static_cast<std::uintptr_t>(attribute.stride);
            glVertexAttribPointer(
                attribute.location,
                static_cast<GLint>(ShaderDataTypeComponentCount(attribute.type)),
                ToGLType(attribute.type),
                static_cast<GLboolean>(attribute.normalized ? GL_TRUE : GL_FALSE),
                static_cast<GLsizei>(attribute.stride),
                reinterpret_cast<const void*>(base + attribute.offset));
        }
        glDrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(m_IndexBuffer->Count()),
                                GL_UNSIGNED_INT, nullptr, static_cast<GLsizei>(instanceCount));
    }

    [[nodiscard]] bool IsValid() const noexcept { return m_Id != 0; }

private:
    GLuint m_Id = 0;
    std::shared_ptr<IVertexBuffer> m_VertexBuffer;
    std::shared_ptr<IIndexBuffer> m_IndexBuffer;
    std::shared_ptr<IVertexBuffer> m_InstanceBuffer;
    std::vector<VertexAttribute> m_Attributes;
    std::vector<VertexAttribute> m_InstanceAttributes;
};

} // namespace

namespace gl {

std::shared_ptr<IVertexBuffer> CreateVertexBuffer(BufferUsage usage) {
    auto buffer = std::make_shared<GLVertexBuffer>(usage);
    return buffer->IsValid() ? buffer : nullptr;
}

std::shared_ptr<IIndexBuffer> CreateIndexBuffer(BufferUsage usage) {
    auto buffer = std::make_shared<GLIndexBuffer>(usage);
    return buffer->IsValid() ? buffer : nullptr;
}

std::shared_ptr<IVertexArray> CreateVertexArray() {
    auto array = std::make_shared<GLVertexArray>();
    return array->IsValid() ? array : nullptr;
}

} // namespace gl

} // namespace gs
