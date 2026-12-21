#include "render/Texture.h"

#include "render/backend/gl/GLInternal.h"

#include "assets/Image.h"
#include "core/Log.h"

#include <glad/glad.h>

#include <memory>

namespace gs {
namespace {

GLint ToGLMinFilter(TextureFilter filter) noexcept {
    return filter == TextureFilter::Nearest ? GL_NEAREST : GL_LINEAR;
}

GLint ToGLMagFilter(TextureFilter filter) noexcept {
    return filter == TextureFilter::Linear ? GL_LINEAR : GL_NEAREST;
}

GLint ToGLWrap(TextureWrap wrap) noexcept {
    return wrap == TextureWrap::Repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
}

class GLTexture final : public ITexture {
public:
    GLTexture(const Image& image, const TextureDesc& desc);
    ~GLTexture() override;

    GLTexture(const GLTexture&) = delete;
    GLTexture& operator=(const GLTexture&) = delete;

    void Bind(u32 slot) const override {
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, m_Id);
    }

    [[nodiscard]] int Width() const noexcept override { return m_Width; }
    [[nodiscard]] int Height() const noexcept override { return m_Height; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Id != 0; }
    [[nodiscard]] u64 NativeId() const noexcept override { return m_Id; }

    bool Upload(const Image& image) override;

private:
    GLuint m_Id = 0;
    int m_Width = 0;
    int m_Height = 0;
    // 重载要重建存储时得知道用哪种内部格式（sRGB 与否）以及要不要重算 mipmap。
    // 两者都从创建时的 desc 来，所以只能存下来。
    GLint m_InternalFormat = GL_RGBA8;
    bool m_Mipmap = false;
};

GLTexture::GLTexture(const Image& image, const TextureDesc& desc) {
    if (image.Empty()) {
        GS_LOG_ERROR("CreateTexture: Image 为空");
        return;
    }

    // 统一走 RGBA：LoadImage 默认就是 4 通道。
    // 其他通道数在这里明确拒绝，避免按错误的行宽读取像素。
    if (image.channels != 4) {
        GS_LOG_ERROR("CreateTexture: 需要 RGBA 图像，实际 {} 通道（请用 LoadImage 默认参数）",
                      image.channels);
        return;
    }

    const int width = desc.width != 0 ? desc.width : image.width;
    const int height = desc.height != 0 ? desc.height : image.height;
    if (width != image.width || height != image.height) {
        GS_LOG_ERROR("CreateTexture: desc 尺寸 {}x{} 与 Image {}x{} 不一致",
                      width, height, image.width, image.height);
        return;
    }

    // 清掉之前遗留的错误，确保下面读到的是本次创建产生的。
    while (glGetError() != GL_NO_ERROR) {
    }

    GLuint id = 0;
    glGenTextures(1, &id);
    if (id == 0) {
        GS_LOG_ERROR("CreateTexture: glGenTextures 失败");
        return;
    }

    glBindTexture(GL_TEXTURE_2D, id);

    const GLint minFilter = ToGLMinFilter(desc.filter);
    const GLint magFilter = ToGLMagFilter(desc.filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter);
    if (desc.mipmap) {
        // 有 mipmap 时，MIN_FILTER 必须选带 MIPMAP 的枚举，缩小才会真正采样
        // 低分辨率层级；否则永远只用第 0 级，mipmap 白生成、远处还会闪烁。
        // 反过来也要注意：没有生成 mipmap 却设成 MIPMAP 过滤，纹理会不完整（采样为黑）。
        const GLint mipFilter = (desc.filter == TextureFilter::Nearest)
                                    ? GL_NEAREST_MIPMAP_NEAREST
                                    : GL_LINEAR_MIPMAP_LINEAR;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mipFilter);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, ToGLWrap(desc.wrap));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, ToGLWrap(desc.wrap));

    // 宽度不是 4 的倍数时，默认的 4 字节行对齐会读错行。
    // GLDevice 初始化时已设过，这里再设一次，让纹理创建不依赖初始化顺序。
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    const GLint internalFormat = desc.sRGB ? GL_SRGB8_ALPHA8 : GL_RGBA8;
    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, width, height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, image.pixels.data());

    if (desc.mipmap) {
        glGenerateMipmap(GL_TEXTURE_2D);
    }

    glBindTexture(GL_TEXTURE_2D, 0);

    if (const GLenum error = glGetError(); error != GL_NO_ERROR) {
        GS_LOG_ERROR("CreateTexture 失败: 0x{:04X}（{}x{}）",
                      static_cast<unsigned>(error), width, height);
        glDeleteTextures(1, &id);
        return;
    }

    m_Id = id;
    m_Width = width;
    m_Height = height;
    m_InternalFormat = internalFormat;
    m_Mipmap = desc.mipmap;
}

bool GLTexture::Upload(const Image& image) {
    if (m_Id == 0) {
        GS_LOG_ERROR("GLTexture::Upload: 纹理无效（创建失败过）");
        return false;
    }
    // 下面两种情况**根本不碰 GPU**，所以旧内容一定还在。
    if (image.Empty()) {
        GS_LOG_ERROR("GLTexture::Upload: Image 为空，保留旧内容");
        return false;
    }
    if (image.channels != 4) {
        GS_LOG_ERROR("GLTexture::Upload: 需要 RGBA 图像，实际 {} 通道（请用 LoadImage 默认参数）",
                      image.channels);
        return false;
    }

    while (glGetError() != GL_NO_ERROR) {
    }

    glBindTexture(GL_TEXTURE_2D, m_Id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    if (image.width == m_Width && image.height == m_Height) {
        // 常见路径：只是改了像素。SubImage 不重新分配存储，也不影响过滤/环绕参数。
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, m_Width, m_Height, GL_RGBA, GL_UNSIGNED_BYTE,
                        image.pixels.data());
        GS_LOG_INFO("纹理内容已原地更新 {}x{}", m_Width, m_Height);
    } else {
        // 尺寸变了：必须重建存储。**纹理名不变**，所以指针与所有引用继续有效，
        // 但图集 UV 是按旧尺寸算的——调用方要自己知道"这张图不能随便改尺寸"。
        glTexImage2D(GL_TEXTURE_2D, 0, m_InternalFormat, image.width, image.height, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, image.pixels.data());
        GS_LOG_INFO("纹理尺寸变化 {}x{} → {}x{}（存储已重建）", m_Width, m_Height, image.width,
                     image.height);
        m_Width = image.width;
        m_Height = image.height;
    }

    if (m_Mipmap) {
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    if (const GLenum error = glGetError(); error != GL_NO_ERROR) {
        GS_LOG_ERROR("GLTexture::Upload 失败: 0x{:04X}（{}x{}）", static_cast<unsigned>(error),
                      image.width, image.height);
        return false;
    }
    return true;
}

GLTexture::~GLTexture() {
    if (m_Id != 0) {
        glDeleteTextures(1, &m_Id);
        m_Id = 0;
    }
}

} // namespace

namespace gl {

std::shared_ptr<ITexture> CreateTexture(const Image& image, const TextureDesc& desc) {
    auto texture = std::make_shared<GLTexture>(image, desc);
    if (!texture->IsValid()) {
        return nullptr;
    }
    return texture;
}

} // namespace gl

} // namespace gs
