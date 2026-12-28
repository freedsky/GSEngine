#include "render/Framebuffer.h"

#include "render/backend/gl/GLInternal.h"

#include <glad/glad.h>

#include <memory>

#include "core/Log.h"

namespace gs {
namespace {

// FBO 的颜色附件需要直接操作 GL 纹理 id，而 GLTexture 的实现藏在
// GLTexture.cpp 里（对外只有 ITexture）。所以这里自己建一张纹理，
// 再用一个最小的 ITexture 实现把它暴露出去——Present 只需要 Bind/Width/Height。
class ColorAttachmentTexture final : public ITexture {
public:
    ColorAttachmentTexture(GLuint id, int width, int height,
                           TextureFormat format = TextureFormat::RGBA8) noexcept
        : m_Id(id), m_Width(width), m_Height(height), m_Format(format) {}

    ~ColorAttachmentTexture() override {
        if (m_Id != 0) {
            glDeleteTextures(1, &m_Id);
        }
    }

    ColorAttachmentTexture(const ColorAttachmentTexture&) = delete;
    ColorAttachmentTexture& operator=(const ColorAttachmentTexture&) = delete;

    void Bind(u32 slot) const override {
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, m_Id);
    }

    [[nodiscard]] int Width() const noexcept override { return m_Width; }
    [[nodiscard]] int Height() const noexcept override { return m_Height; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Id != 0; }

    // 颜色附件的 GL 纹理名：给需要把它贴进别处（如 ImGui::Image）的集成层用。
    [[nodiscard]] u64 NativeId() const noexcept override { return m_Id; }
    [[nodiscard]] TextureFormat Format() const noexcept override { return m_Format; }

    // 渲染目标的存储由 FBO 管，往里"上传一张图片"没有语义。
    // 这里显式拒绝，而不是在 ITexture 里给个默认空实现：
    // 将来再加一种纹理时，编译器会提醒"这个也得想清楚支不支持热重载"。
    bool Upload(const Image&) override { return false; }

private:
    GLuint m_Id = 0;
    int m_Width = 0;
    int m_Height = 0;
    TextureFormat m_Format = TextureFormat::RGBA8;
};

// 深度附件纹理视图（M15.0 depthSampleable）：与 ColorAttachmentTexture 同构，
// 暴露 GL 纹理名供后续阴影/后处理采样；存储由 FBO 管，Upload 拒绝。
class DepthAttachmentTexture final : public ITexture {
public:
    DepthAttachmentTexture(GLuint id, int width, int height) noexcept
        : m_Id(id), m_Width(width), m_Height(height) {}

    ~DepthAttachmentTexture() override {
        if (m_Id != 0) {
            glDeleteTextures(1, &m_Id);
        }
    }

    DepthAttachmentTexture(const DepthAttachmentTexture&) = delete;
    DepthAttachmentTexture& operator=(const DepthAttachmentTexture&) = delete;

    void Bind(u32 slot) const override {
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, m_Id);
    }

    [[nodiscard]] int Width() const noexcept override { return m_Width; }
    [[nodiscard]] int Height() const noexcept override { return m_Height; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Id != 0; }
    [[nodiscard]] u64 NativeId() const noexcept override { return m_Id; }
    [[nodiscard]] TextureFormat Format() const noexcept override { return TextureFormat::Depth32F; }
    bool Upload(const Image&) override { return false; }

private:
    GLuint m_Id = 0;
    int m_Width = 0;
    int m_Height = 0;
};

class GLFramebuffer final : public IFramebuffer {
public:
    explicit GLFramebuffer(const FramebufferDesc& desc);
    ~GLFramebuffer() override;

    GLFramebuffer(const GLFramebuffer&) = delete;
    GLFramebuffer& operator=(const GLFramebuffer&) = delete;

    void Bind() const override {
        glBindFramebuffer(GL_FRAMEBUFFER, m_Fbo);
        // 顺手把视口设成目标尺寸：调用方几乎总是紧接着要设它，
        // 忘了设的表现是"只画了左下角一块"，很难联想到视口。
        glViewport(0, 0, m_Width, m_Height);
    }

    void Unbind() const override { glBindFramebuffer(GL_FRAMEBUFFER, 0); }

    bool Resize(int width, int height) override;

    // depth=true 时才可能有深度附件（renderbuffer 或 depthSampleable 纹理）；
    // 没有时清深度是无操作（不报错）。
    void ClearDepth() const override {
        if (m_DepthRbo == 0 && m_DepthTex == 0) {
            return;
        }
        // glClear 的深度写入由 depthMask 控制，与深度测试开关无关：
        // 先确保可写，再清到 1.0（远平面值）。不改变深度测试开关/比较函数。
        glDepthMask(GL_TRUE);
        glClearDepth(1.0);
        glClear(GL_DEPTH_BUFFER_BIT);
    }

    [[nodiscard]] bool HasDepth() const noexcept override {
        return m_DepthRbo != 0 || m_DepthTex != 0;
    }

    [[nodiscard]] const ITexture* ColorAttachment() const override {
        return m_Color.get();
    }
    [[nodiscard]] const ITexture* DepthAttachment() const noexcept override {
        return m_DepthAttachment.get();
    }
    [[nodiscard]] int Width() const noexcept override { return m_Width; }
    [[nodiscard]] int Height() const noexcept override { return m_Height; }
    [[nodiscard]] bool IsValid() const noexcept override {
        return m_Fbo != 0 && m_Color != nullptr;
    }

    // M16.0：颜色附件 → RGBA8（glReadPixels 原生自底向上，读后翻成自顶向下，与 VK 口径一致）。
    [[nodiscard]] bool ReadPixels(std::vector<u8>& out) const override {
        if (!IsValid() || m_Width <= 0 || m_Height <= 0) {
            return false;
        }
        // 只回读 RGBA8 附件（RGBA16F 的 HDR 目标不在本接口口径内）。
        if (m_Desc.colorFormat != TextureFormat::RGBA8) {
            GS_LOG_ERROR("Framebuffer: ReadPixels 仅支持 RGBA8 颜色附件");
            return false;
        }
        const std::size_t rowBytes = static_cast<std::size_t>(m_Width) * 4u;
        std::vector<u8> bottomUp(rowBytes * static_cast<std::size_t>(m_Height));
        GLint prevReadFbo = 0;
        GLint prevPack = 4;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFbo);
        glGetIntegerv(GL_PACK_ALIGNMENT, &prevPack);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_Fbo);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, m_Width, m_Height, GL_RGBA, GL_UNSIGNED_BYTE, bottomUp.data());
        const GLenum err = glGetError();
        glPixelStorei(GL_PACK_ALIGNMENT, prevPack);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(prevReadFbo));
        if (err != GL_NO_ERROR) {
            GS_LOG_ERROR("Framebuffer: glReadPixels 失败（GL 错误 0x{:X}）", static_cast<unsigned>(err));
            return false;
        }
        out.resize(bottomUp.size());
        for (int y = 0; y < m_Height; ++y) {
            const u8* src = bottomUp.data() + rowBytes * static_cast<std::size_t>(m_Height - 1 - y);
            u8* dst = out.data() + rowBytes * static_cast<std::size_t>(y);
            std::copy(src, src + rowBytes, dst);
        }
        return true;
    }

private:
    // 按 desc 重建颜色（以及可选深度）附件并挂到 FBO 上；失败时返回 false 并清理。
    bool CreateAttachments(const FramebufferDesc& desc, int width, int height);
    void DestroyAttachments();
    void Destroy();

    GLuint m_Fbo = 0;
    GLuint m_DepthRbo = 0;   // GL_DEPTH_COMPONENT24 渲染缓冲；depth=false 或无采样需求时
    GLuint m_DepthTex = 0;   // depthSampleable=true 时的 GL_DEPTH_COMPONENT32F 纹理
    std::shared_ptr<ColorAttachmentTexture> m_Color;
    std::shared_ptr<DepthAttachmentTexture> m_DepthAttachment;
    FramebufferDesc m_Desc;
    int m_Width = 0;
    int m_Height = 0;
};

GLFramebuffer::GLFramebuffer(const FramebufferDesc& desc) : m_Desc(desc) {
    if (desc.width <= 0 || desc.height <= 0) {
        GS_LOG_ERROR("Framebuffer: 尺寸非法 ({}x{})", desc.width, desc.height);
        return;
    }
    if (desc.colorFormat != TextureFormat::RGBA8 && desc.colorFormat != TextureFormat::RGBA16F) {
        GS_LOG_ERROR("Framebuffer: 不支持的颜色格式（{}；仅 RGBA8 / RGBA16F）",
                     static_cast<int>(desc.colorFormat));
        return;
    }
    if (desc.depthSampleable && !desc.depth) {
        GS_LOG_ERROR("Framebuffer: depthSampleable=true 需要同时 depth=true");
        return;
    }

    glGenFramebuffers(1, &m_Fbo);
    if (m_Fbo == 0) {
        GS_LOG_ERROR("Framebuffer: glGenFramebuffers 失败");
        return;
    }

    if (!CreateAttachments(desc, desc.width, desc.height)) {
        Destroy();
        return;
    }

    GS_LOG_INFO("Framebuffer 已创建: {}x{}（{}）", m_Width, m_Height,
                 desc.filter == TextureFilter::Nearest ? "Nearest" : "Linear");
}

GLFramebuffer::~GLFramebuffer() {
    Destroy();
}

bool GLFramebuffer::CreateAttachments(const FramebufferDesc& desc, int width,
                                      int height) {
    // 先清空可能残留的 GL 错误：glGetError 是累积的，
    // 之前别处留下的错误会被误判成本次创建失败。
    while (glGetError() != GL_NO_ERROR) {
    }

    GLuint textureId = 0;
    glGenTextures(1, &textureId);
    if (textureId == 0) {
        GS_LOG_ERROR("Framebuffer: glGenTextures 失败");
        return false;
    }

    glBindTexture(GL_TEXTURE_2D, textureId);

    // 内部格式决定存储精度；外部格式/类型对 FBO 附件没有意义（不传数据），
    // 但 glTexImage2D 需要合法值：RGBA8 用 RGBA/UNSIGNED_BYTE，RGBA16F 用 RGBA/FLOAT。
    const bool hdr = desc.colorFormat == TextureFormat::RGBA16F;
    const GLint internalFormat =
        hdr ? GL_RGBA16F : (desc.sRGB ? GL_SRGB8_ALPHA8 : GL_RGBA8);
    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, width, height, 0, GL_RGBA,
                 hdr ? GL_FLOAT : GL_UNSIGNED_BYTE, nullptr);

    // 采样参数：放大时必须 Nearest，否则像素图会糊成一片灰边。
    const GLint filter =
        (desc.filter == TextureFilter::Nearest) ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);

    // 边缘必须 clamp：采样点落在像素中心之外时，Repeat 会取到对侧的像素，
    // 表现为画面边缘出现一条来自另一侧的花纹。
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // 解绑纹理单元，避免它被当成"当前 2D 纹理"参与后面的绘制（采样到正在写入的目标 = 未定义行为）。
    glBindTexture(GL_TEXTURE_2D, 0);

    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        GS_LOG_ERROR("Framebuffer: 颜色附件创建失败 (GL error 0x{:X})", error);
        glDeleteTextures(1, &textureId);
        return false;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, m_Fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           textureId, 0);

    // 可选深度附件：depth 默认 false 时这里完全不建（保持 2D 的单颜色附件布局）。
    // depthSampleable=true 时建 GL_DEPTH_COMPONENT32F 纹理（可被采样，配合 compare 做阴影），
    // 否则沿用 M6 的 GL_DEPTH_COMPONENT24 renderbuffer。
    GLuint depthRbo = 0;
    GLuint depthTex = 0;
    if (desc.depth) {
        if (desc.depthSampleable) {
            glGenTextures(1, &depthTex);
            if (depthTex == 0) {
                GS_LOG_ERROR("Framebuffer: glGenTextures(深度) 失败");
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glDeleteTextures(1, &textureId);
                return false;
            }
            glBindTexture(GL_TEXTURE_2D, depthTex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0,
                         GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTex,
                                   0);

            const GLenum depthError = glGetError();
            if (depthError != GL_NO_ERROR) {
                GS_LOG_ERROR("Framebuffer: 深度纹理附件创建失败 (GL error 0x{:X})", depthError);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glDeleteTextures(1, &depthTex);
                glDeleteTextures(1, &textureId);
                return false;
            }
        } else {
            glGenRenderbuffers(1, &depthRbo);
            if (depthRbo == 0) {
                GS_LOG_ERROR("Framebuffer: glGenRenderbuffers(深度) 失败");
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glDeleteTextures(1, &textureId);
                return false;
            }
            glBindRenderbuffer(GL_RENDERBUFFER, depthRbo);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                                      depthRbo);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);

            const GLenum depthError = glGetError();
            if (depthError != GL_NO_ERROR) {
                GS_LOG_ERROR("Framebuffer: 深度附件创建失败 (GL error 0x{:X})", depthError);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glDeleteRenderbuffers(1, &depthRbo);
                glDeleteTextures(1, &textureId);
                return false;
            }
        }
    }

    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    if (status != GL_FRAMEBUFFER_COMPLETE) {
        GS_LOG_ERROR("Framebuffer 不完整 (status 0x{:X})", status);
        if (depthRbo != 0) {
            glDeleteRenderbuffers(1, &depthRbo);
        }
        if (depthTex != 0) {
            glDeleteTextures(1, &depthTex);
        }
        glDeleteTextures(1, &textureId);
        return false;
    }

    // 颜色附件始终存在；深度附件按 desc.depth 决定。
    m_Color = std::make_shared<ColorAttachmentTexture>(textureId, width, height,
                                                       desc.colorFormat);
    if (depthTex != 0) {
        m_DepthTex = depthTex;
        m_DepthAttachment = std::make_shared<DepthAttachmentTexture>(depthTex, width, height);
    }
    m_DepthRbo = depthRbo;
    m_Width = width;
    m_Height = height;
    return true;
}

bool GLFramebuffer::Resize(int width, int height) {
    if (width <= 0 || height <= 0) {
        GS_LOG_ERROR("Framebuffer::Resize: 尺寸非法 ({}x{})", width, height);
        return false;
    }
    if (width == m_Width && height == m_Height) {
        return true;
    }
    if (m_Fbo == 0) {
        return false;
    }

    // 先释放旧附件（颜色纹理 + 深度 renderbuffer）再重建：旧纹理可能在别处还被引用
    // （Present 刚用过），shared_ptr 会等到最后一个使用者放手才真正删除。
    DestroyAttachments();

    if (!CreateAttachments(m_Desc, width, height)) {
        Destroy();
        return false;
    }

    GS_LOG_INFO("Framebuffer 已重建: {}x{}", m_Width, m_Height);
    return true;
}

void GLFramebuffer::DestroyAttachments() {
    m_Color.reset();
    m_DepthAttachment.reset();
    if (m_DepthTex != 0) {
        glDeleteTextures(1, &m_DepthTex);
        m_DepthTex = 0;
    }
    if (m_DepthRbo != 0) {
        glDeleteRenderbuffers(1, &m_DepthRbo);
        m_DepthRbo = 0;
    }
}

void GLFramebuffer::Destroy() {
    DestroyAttachments();
    if (m_Fbo != 0) {
        glDeleteFramebuffers(1, &m_Fbo);
        m_Fbo = 0;
    }
    m_Width = 0;
    m_Height = 0;
}

} // namespace

namespace gl {

std::unique_ptr<IFramebuffer> CreateFramebuffer(const FramebufferDesc& desc) {
    auto framebuffer = std::make_unique<GLFramebuffer>(desc);
    if (!framebuffer->IsValid()) {
        return nullptr;
    }
    return framebuffer;
}

} // namespace gl

} // namespace gs
