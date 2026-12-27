#include "render/GraphicsBackend.h"

#include "core/Log.h"
#include "render/Buffer.h"
#include "render/Device.h"
#include "render/Framebuffer.h"
#include "render/Presenter.h"
#include "render/Renderer2D.h"
#include "render/Renderer3D.h"
#include "render/Shader.h"
#include "render/Texture.h"
#include "render/UniformBuffer.h"
#include "render/backend/gl/GLBackend.h"
#include "render/backend/vk/VKBackend.h"

#include <array>
#include <memory>

// 中性调度层：本文件不含 glad / vulkan 头，只认识 IGraphicsBackend 接口。
// 这里同时是全部公共 CreateXxx 工厂的唯一实现（签名与拆分前完全一致）。

namespace gs {
namespace {

// 下标按 GraphicsApi 的枚举值（Auto=0 不占槽）。
constexpr std::size_t kBackendSlots = 4;

std::array<std::unique_ptr<IGraphicsBackend>, kBackendSlots> g_Backends{};
IGraphicsBackend* g_Active = nullptr;

[[nodiscard]] std::size_t SlotOf(GraphicsApi api) noexcept {
    switch (api) {
        case GraphicsApi::OpenGL: return 1;
        case GraphicsApi::Vulkan: return 2;
        case GraphicsApi::Auto:
        default: return 0;   // 0 槽永远为空：Auto 不是具体后端
    }
}

// "没有激活后端"是接线错误，但公共工厂可能被高频调用；只在第一次失败时喊一声。
[[nodiscard]] IGraphicsBackend* RequireActive(const char* what) noexcept {
    IGraphicsBackend* backend = g_Active;
    if (backend == nullptr) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            GS_LOG_ERROR("{}: 没有激活的图形后端（后端未注册或 Initialize 尚未成功）", what);
        }
    }
    return backend;
}

} // namespace

void RegisterAllBuiltinBackends() {
    // 幂等：只有槽位为空才创建。
    // 显式注册而不是静态对象自注册：GSEngine.lib 是静态库，无人引用的全局对象会被裁剪。
    if (g_Backends[SlotOf(GraphicsApi::OpenGL)] == nullptr) {
        g_Backends[SlotOf(GraphicsApi::OpenGL)] = std::make_unique<GLBackend>();
    }
    if (g_Backends[SlotOf(GraphicsApi::Vulkan)] == nullptr) {
        g_Backends[SlotOf(GraphicsApi::Vulkan)] = std::make_unique<VKBackend>();
    }
    // 将来的 DirectX 12 后端同样在此注册一个槽位（GraphicsApi 枚举 + SlotOf 同步）。
}

IGraphicsBackend* FindBackend(GraphicsApi api) noexcept {
    const std::size_t slot = SlotOf(api);
    return slot != 0 ? g_Backends[slot].get() : nullptr;
}

void SetActiveBackend(IGraphicsBackend* backend) noexcept {
    g_Active = backend;
}

IGraphicsBackend* ActiveBackend() noexcept {
    return g_Active;
}

GraphicsApi ActiveApi() noexcept {
    return g_Active != nullptr ? g_Active->Api() : GraphicsApi::Auto;
}

// ---- 公共工厂：签名不变，全部转发给当前激活后端 ----

std::shared_ptr<ITexture> CreateTexture(const Image& image, const TextureDesc& desc) {
    IGraphicsBackend* backend = RequireActive("CreateTexture");
    return backend != nullptr ? backend->CreateTexture(image, desc) : nullptr;
}

std::shared_ptr<ITexture> CreateEmptyTexture(int width, int height, const TextureDesc& desc) {
    IGraphicsBackend* backend = RequireActive("CreateEmptyTexture");
    return backend != nullptr ? backend->CreateEmptyTexture(width, height, desc) : nullptr;
}

std::unique_ptr<IShader> CreateShader(const ShaderSource& source) {
    IGraphicsBackend* backend = RequireActive("CreateShader");
    return backend != nullptr ? backend->CreateShader(source) : nullptr;
}

std::unique_ptr<IFramebuffer> CreateFramebuffer(const FramebufferDesc& desc) {
    IGraphicsBackend* backend = RequireActive("CreateFramebuffer");
    return backend != nullptr ? backend->CreateFramebuffer(desc) : nullptr;
}

std::unique_ptr<IPresenter> CreatePresenter() {
    IGraphicsBackend* backend = RequireActive("CreatePresenter");
    return backend != nullptr ? backend->CreatePresenter() : nullptr;
}

std::unique_ptr<IRenderer2D> CreateRenderer2D(const ShaderSource& spriteShader) {
    IGraphicsBackend* backend = RequireActive("CreateRenderer2D");
    return backend != nullptr ? backend->CreateRenderer2D(spriteShader) : nullptr;
}

std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader) {
    IGraphicsBackend* backend = RequireActive("CreateRenderer3D");
    return backend != nullptr ? backend->CreateRenderer3D(meshShader, nullptr) : nullptr;
}

std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader,
                                              const ShaderSource& instancedShader) {
    IGraphicsBackend* backend = RequireActive("CreateRenderer3D");
    return backend != nullptr ? backend->CreateRenderer3D(meshShader, &instancedShader) : nullptr;
}

std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader,
                                              const ShaderSource& instancedShader,
                                              const Renderer3DShadowShaders& shadowShaders) {
    IGraphicsBackend* backend = RequireActive("CreateRenderer3D");
    return backend != nullptr
               ? backend->CreateRenderer3D(meshShader, &instancedShader, shadowShaders.depth,
                                           shadowShaders.debug)
               : nullptr;
}

std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader,
                                              const ShaderSource& instancedShader,
                                              const Renderer3DShadowShaders& shadowShaders,
                                              const Renderer3DPostShaders& postShaders) {
    IGraphicsBackend* backend = RequireActive("CreateRenderer3D");
    return backend != nullptr
               ? backend->CreateRenderer3D(meshShader, &instancedShader, shadowShaders.depth,
                                           shadowShaders.debug, &postShaders)
               : nullptr;
}

std::unique_ptr<IRenderer3D> IGraphicsBackend::CreateRenderer3D(
    const ShaderSource& meshShader, const ShaderSource* instancedShader,
    const ShaderSource* shadowDepthShader, const ShaderSource* shadowDebugShader,
    const Renderer3DPostShaders* postShaders) {
    (void)postShaders;
    return CreateRenderer3D(meshShader, instancedShader, shadowDepthShader, shadowDebugShader);
}

std::shared_ptr<IVertexBuffer> CreateVertexBuffer(BufferUsage usage) {
    IGraphicsBackend* backend = RequireActive("CreateVertexBuffer");
    return backend != nullptr ? backend->CreateVertexBuffer(usage) : nullptr;
}

std::shared_ptr<IIndexBuffer> CreateIndexBuffer(BufferUsage usage) {
    IGraphicsBackend* backend = RequireActive("CreateIndexBuffer");
    return backend != nullptr ? backend->CreateIndexBuffer(usage) : nullptr;
}

std::shared_ptr<IVertexArray> CreateVertexArray() {
    IGraphicsBackend* backend = RequireActive("CreateVertexArray");
    return backend != nullptr ? backend->CreateVertexArray() : nullptr;
}

std::shared_ptr<IUniformBuffer> CreateUniformBuffer(u32 sizeBytes, BufferUsage usage) {
    IGraphicsBackend* backend = RequireActive("CreateUniformBuffer");
    return backend != nullptr ? backend->CreateUniformBuffer(sizeBytes, usage) : nullptr;
}

} // namespace gs
