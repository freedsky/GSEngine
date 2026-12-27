#pragma once

#include "render/GraphicsBackend.h"

namespace gs {

// OpenGL 3.3 Core 后端：把原有 GLDevice / GLTexture / GLShader / GLBuffer /
// GLFramebuffer / GLPresenter / GLRenderer2D 收编到统一的 IGraphicsBackend 后面。
// 所有 gl*/GL_* 符号仍然只出现在本目录的 .cpp 里；本头文件不出现任何 GL 类型。
class GLBackend final : public IGraphicsBackend {
public:
    GLBackend() = default;
    ~GLBackend() override;

    GLBackend(const GLBackend&) = delete;
    GLBackend& operator=(const GLBackend&) = delete;

    [[nodiscard]] GraphicsApi Api() const noexcept override { return GraphicsApi::OpenGL; }
    [[nodiscard]] const char* Name() const noexcept override { return "OpenGL"; }

    [[nodiscard]] bool Init(IWindow& window) override;
    void Shutdown() override;

    [[nodiscard]] IDevice* Device() noexcept override { return m_Device.get(); }

    [[nodiscard]] std::shared_ptr<ITexture> CreateTexture(const Image& image,
                                                          const TextureDesc& desc) override;
    [[nodiscard]] std::shared_ptr<ITexture> CreateEmptyTexture(int width, int height,
                                                               const TextureDesc& desc) override;
    [[nodiscard]] std::unique_ptr<IShader> CreateShader(const ShaderSource& source) override;
    [[nodiscard]] std::unique_ptr<IFramebuffer> CreateFramebuffer(
        const FramebufferDesc& desc) override;
    [[nodiscard]] std::unique_ptr<IPresenter> CreatePresenter() override;
    [[nodiscard]] std::unique_ptr<IRenderer2D> CreateRenderer2D(
        const ShaderSource& spriteShader) override;
    [[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(
        const ShaderSource& meshShader, const ShaderSource* instancedShader) override;
    [[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(
        const ShaderSource& meshShader, const ShaderSource* instancedShader,
        const ShaderSource* shadowDepthShader, const ShaderSource* shadowDebugShader,
        const Renderer3DPostShaders* postShaders = nullptr) override;
    [[nodiscard]] std::shared_ptr<IVertexBuffer> CreateVertexBuffer(BufferUsage usage) override;
    [[nodiscard]] std::shared_ptr<IIndexBuffer> CreateIndexBuffer(BufferUsage usage) override;
    [[nodiscard]] std::shared_ptr<IVertexArray> CreateVertexArray() override;
    [[nodiscard]] std::shared_ptr<IUniformBuffer> CreateUniformBuffer(
        u32 sizeBytes, BufferUsage usage) override;

private:
    // 设备由后端持有；Application 通过 Device() 拿到观察指针。
    std::unique_ptr<IDevice> m_Device;
};

} // namespace gs
