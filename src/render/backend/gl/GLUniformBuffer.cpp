#include "render/UniformBuffer.h"

#include "render/backend/gl/GLInternal.h"

#include <glad/glad.h>

#include <cstddef>
#include <memory>

#include "core/Log.h"

namespace gs {
namespace {

class GLUniformBuffer final : public IUniformBuffer {
public:
    GLUniformBuffer(u32 sizeBytes, BufferUsage usage) : m_Size(sizeBytes) {
        if (sizeBytes == 0) {
            GS_LOG_ERROR("UniformBuffer: 大小不能为 0");
            return;
        }
        glGenBuffers(1, &m_Id);
        if (m_Id == 0) {
            GS_LOG_ERROR("UniformBuffer: glGenBuffers 失败");
            return;
        }
        glBindBuffer(GL_UNIFORM_BUFFER, m_Id);
        const GLenum usageHint = (usage == BufferUsage::Dynamic) ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW;
        glBufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(sizeBytes), nullptr, usageHint);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
        if (const GLenum error = glGetError(); error != GL_NO_ERROR) {
            GS_LOG_ERROR("UniformBuffer: 创建失败 (GL error 0x{:X}, {} 字节)", error, sizeBytes);
            glDeleteBuffers(1, &m_Id);
            m_Id = 0;
            return;
        }
        m_Valid = true;
    }

    ~GLUniformBuffer() override {
        if (m_Id != 0) {
            glDeleteBuffers(1, &m_Id);
            m_Id = 0;
        }
    }

    void SetData(const void* data, std::size_t sizeBytes) override {
        if (!m_Valid || data == nullptr || sizeBytes == 0) {
            return;
        }
        if (sizeBytes > m_Size) {
            GS_LOG_WARN("UniformBuffer: SetData 大小 {} 超过容量 {}，已忽略", sizeBytes, m_Size);
            return;
        }
        glBindBuffer(GL_UNIFORM_BUFFER, m_Id);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(sizeBytes), data);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }

    void Bind(u32 binding) const override {
        if (m_Valid) {
            glBindBufferBase(GL_UNIFORM_BUFFER, binding, m_Id);
        }
    }

    [[nodiscard]] u32 Size() const noexcept override { return m_Size; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

    [[nodiscard]] bool ReadBack(void* out, u32 sizeBytes) const override {
        if (!m_Valid || out == nullptr || sizeBytes == 0 || sizeBytes > m_Size) {
            return false;
        }
        while (glGetError() != GL_NO_ERROR) {
        }
        glBindBuffer(GL_UNIFORM_BUFFER, m_Id);
        glGetBufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(sizeBytes), out);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
        return glGetError() == GL_NO_ERROR;
    }

private:
    GLuint m_Id = 0;
    u32 m_Size = 0;
    bool m_Valid = false;
};

} // namespace

namespace gl {

std::shared_ptr<IUniformBuffer> CreateUniformBuffer(u32 sizeBytes, BufferUsage usage) {
    auto buffer = std::make_shared<GLUniformBuffer>(sizeBytes, usage);
    if (!buffer->IsValid()) {
        return nullptr;
    }
    return buffer;
}

} // namespace gl

} // namespace gs
