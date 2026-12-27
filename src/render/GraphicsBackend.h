#pragma once

#include <memory>

#include "core/Types.h"
#include "render/GraphicsApi.h"

namespace gs {

class IDevice;
class IWindow;
class ITexture;
class IShader;
class IFramebuffer;
class IPresenter;
class IRenderer2D;
class IRenderer3D;
class IVertexBuffer;
class IIndexBuffer;
class IVertexArray;
class IUniformBuffer;
struct Image;
struct TextureDesc;
struct FramebufferDesc;
struct ShaderSource;
struct Renderer3DPostShaders;
enum class BufferUsage : u8;

// 一个图形后端 = 一套设备生命周期 + 一整套资源工厂。
//
// 约定：
//   - 公共头文件里声明的 CreateTexture / CreateShader / ... 签名不变，唯一实现在
//     render/backend/BackendRegistry.cpp，内部只做"转发给当前激活后端"这一件事；
//   - 每个后端（gl/、vk/、将来的 d3d12/）只实现本接口，彼此不 include、不共享私有头、
//     不出现对方的符号；删掉某个后端目录，其他后端仍然可以编译链接；
//   - 生命周期：RegisterAllBuiltinBackends() 在 Application::Initialize 开头调用一次 →
//     Init(window) 建设备/上下文/交换链（失败返回 false，原因写日志，不抛异常）→
//     Application 关停时先销毁所有资源，再 Shutdown()，最后释放窗口（Vulkan 的 surface 依附于窗口）。
//
// 线程模型与现有引擎一致：单设备、单线程（主线程）创建与使用所有资源。
class IGraphicsBackend {
public:
    virtual ~IGraphicsBackend() = default;

    IGraphicsBackend(const IGraphicsBackend&) = delete;
    IGraphicsBackend& operator=(const IGraphicsBackend&) = delete;

    // 本后端对应的 API（永远不会是 Auto）与日志用名字（"OpenGL" / "Vulkan"）。
    [[nodiscard]] virtual GraphicsApi Api() const noexcept = 0;
    [[nodiscard]] virtual const char* Name() const noexcept = 0;

    // 绑定窗口并建立设备（GL：加载函数/设初始状态；VK：instance/device/swapchain）。
    // 失败返回 false 且已写错误日志；调用方负责销毁窗口并尝试下一个候选。
    [[nodiscard]] virtual bool Init(IWindow& window) = 0;
    virtual void Shutdown() = 0;

    // 设备指针由后端拥有，生命周期为 Init 成功之后 ~ Shutdown 之前；未初始化时为 nullptr。
    [[nodiscard]] virtual IDevice* Device() noexcept = 0;

    // ---- 资源工厂：与公共 CreateXxx 一一对应 ----
    [[nodiscard]] virtual std::shared_ptr<ITexture> CreateTexture(const Image& image,
                                                                  const TextureDesc& desc) = 0;
    [[nodiscard]] virtual std::shared_ptr<ITexture> CreateEmptyTexture(int width, int height,
                                                                       const TextureDesc& desc) {
        (void)width;
        (void)height;
        (void)desc;
        return nullptr;
    }
    [[nodiscard]] virtual std::unique_ptr<IShader> CreateShader(const ShaderSource& source) = 0;
    [[nodiscard]] virtual std::unique_ptr<IFramebuffer> CreateFramebuffer(
        const FramebufferDesc& desc) = 0;
    [[nodiscard]] virtual std::unique_ptr<IPresenter> CreatePresenter() = 0;
    [[nodiscard]] virtual std::unique_ptr<IRenderer2D> CreateRenderer2D(
        const ShaderSource& spriteShader) = 0;
    // 3D 渲染器工厂（与 2D 完全独立；失败返回 nullptr，只降级 3D 层）。
    // instancedShader 可空：为空时关闭自动实例化合批（逐物体绘制）；非空则同时创建实例化管线。
    [[nodiscard]] virtual std::unique_ptr<IRenderer3D> CreateRenderer3D(
        const ShaderSource& meshShader, const ShaderSource* instancedShader) = 0;
    // M15.3：带阴影通道着色器（shadowdepth / shadowdebug）的版本；旧后端默认忽略阴影着色器。
    // M15.5：postShaders 可空（为空 = 不启用 HDR 后处理链，保持旧 LDR 路径）。
    // 实现放 BackendRegistry.cpp（必须见到 IRenderer3D 完整类型才能返回 unique_ptr）。
    [[nodiscard]] virtual std::unique_ptr<IRenderer3D> CreateRenderer3D(
        const ShaderSource& meshShader, const ShaderSource* instancedShader,
        const ShaderSource* shadowDepthShader, const ShaderSource* shadowDebugShader,
        const Renderer3DPostShaders* postShaders = nullptr);
    [[nodiscard]] virtual std::shared_ptr<IVertexBuffer> CreateVertexBuffer(BufferUsage usage) = 0;
    [[nodiscard]] virtual std::shared_ptr<IIndexBuffer> CreateIndexBuffer(BufferUsage usage) = 0;
    [[nodiscard]] virtual std::shared_ptr<IVertexArray> CreateVertexArray() = 0;
    // 帧级 uniform 块缓冲（M15.0）：光照 UBO 等。默认返回空（旧后端未实现）。
    [[nodiscard]] virtual std::shared_ptr<IUniformBuffer> CreateUniformBuffer(u32 sizeBytes,
                                                                             BufferUsage usage) {
        (void)sizeBytes;
        (void)usage;
        return nullptr;
    }

protected:
    IGraphicsBackend() = default;
};

// 注册全部内置后端（幂等）。由组合根在启动时显式调用：
// 引擎是静态库，不依赖全局对象自注册——那会被链接器裁剪，表现为"注册表为空、资源全 null"。
void RegisterAllBuiltinBackends();

// 按 API 查后端单例；未注册或传 Auto 返回 nullptr。
[[nodiscard]] IGraphicsBackend* FindBackend(GraphicsApi api) noexcept;

// 指定当前激活后端（Application 在 Init 成功后调用；传 nullptr 表示停用）。
void SetActiveBackend(IGraphicsBackend* backend) noexcept;

// 当前激活后端；未激活时为 nullptr。
[[nodiscard]] IGraphicsBackend* ActiveBackend() noexcept;

// 当前激活后端的 API；未激活时返回 GraphicsApi::Auto。
[[nodiscard]] GraphicsApi ActiveApi() noexcept;

} // namespace gs
