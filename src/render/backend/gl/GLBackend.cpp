#include "render/backend/gl/GLBackend.h"

#include "core/Log.h"
#include "platform/Window.h"
#include "render/Buffer.h"
#include "render/Device.h"
#include "render/Framebuffer.h"
#include "render/Presenter.h"
#include "render/Renderer2D.h"
#include "render/Renderer3D.h"
#include "render/Shader.h"
#include "render/Texture.h"
#include "render/UniformBuffer.h"
#include "render/backend/gl/GLInternal.h"

#include <memory>

namespace gs {

GLBackend::~GLBackend() {
    Shutdown();
}

bool GLBackend::Init(IWindow& window) {
    if (m_Device != nullptr) {
        // 重复 Init：按旧状态收尾再重建，保证行为确定。
        Shutdown();
    }

    // 窗口的创建方式必须与后端匹配：GL 后端需要一个带 GL 上下文的窗口。
    // 这一步失败说明是调用方选错了 WindowDesc.api，属于接线错误，明确报出来。
    if (window.Api() != GraphicsApi::OpenGL) {
        GS_LOG_ERROR("GLBackend::Init: 窗口不是以 OpenGL 方式创建的（当前 {}）",
                     ToString(window.Api()));
        return false;
    }

    // 原有 GLDevice::Init 负责加载 glad、设置混合/深度/视口等初始状态。
    auto device = gl::CreateDevice();
    if (!device || !device->Init(window)) {
        m_Device.reset();
        return false;
    }

    m_Device = std::move(device);
    return true;
}

void GLBackend::Shutdown() {
    if (m_Device != nullptr) {
        m_Device->Shutdown();
        m_Device.reset();
    }
}

std::shared_ptr<ITexture> GLBackend::CreateTexture(const Image& image, const TextureDesc& desc) {
    return gl::CreateTexture(image, desc);
}

std::shared_ptr<ITexture> GLBackend::CreateEmptyTexture(int width, int height,
                                                        const TextureDesc& desc) {
    return gl::CreateEmptyTexture(width, height, desc);
}

std::unique_ptr<IShader> GLBackend::CreateShader(const ShaderSource& source) {
    return gl::CreateShader(source);
}

std::unique_ptr<IFramebuffer> GLBackend::CreateFramebuffer(const FramebufferDesc& desc) {
    return gl::CreateFramebuffer(desc);
}

std::unique_ptr<IPresenter> GLBackend::CreatePresenter() {
    return gl::CreatePresenter();
}

std::unique_ptr<IRenderer2D> GLBackend::CreateRenderer2D(const ShaderSource& spriteShader) {
    return gl::CreateRenderer2D(spriteShader);
}

std::unique_ptr<IRenderer3D> GLBackend::CreateRenderer3D(const ShaderSource& meshShader,
                                                         const ShaderSource* instancedShader) {
    return gl::CreateRenderer3D(meshShader, instancedShader);
}

std::unique_ptr<IRenderer3D> GLBackend::CreateRenderer3D(
    const ShaderSource& meshShader, const ShaderSource* instancedShader,
    const ShaderSource* shadowDepthShader, const ShaderSource* shadowDebugShader,
    const Renderer3DPostShaders* postShaders) {
    return gl::CreateRenderer3D(meshShader, instancedShader, shadowDepthShader,
                                shadowDebugShader, postShaders);
}

std::shared_ptr<IVertexBuffer> GLBackend::CreateVertexBuffer(BufferUsage usage) {
    return gl::CreateVertexBuffer(usage);
}

std::shared_ptr<IIndexBuffer> GLBackend::CreateIndexBuffer(BufferUsage usage) {
    return gl::CreateIndexBuffer(usage);
}

std::shared_ptr<IVertexArray> GLBackend::CreateVertexArray() {
    return gl::CreateVertexArray();
}

std::shared_ptr<IUniformBuffer> GLBackend::CreateUniformBuffer(u32 sizeBytes, BufferUsage usage) {
    return gl::CreateUniformBuffer(sizeBytes, usage);
}

} // namespace gs
