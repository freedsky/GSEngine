#pragma once

#include <memory>

#include "core/Types.h"

namespace gs {

class IDevice;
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

// OpenGL 后端（backend/gl/）的内部创建函数。
//
// 为什么用 gl:: 命名空间而不是直接调公共 CreateXxx：
//   1. 公共 CreateXxx 会转发给"当前激活后端"，GL 内部互相创建资源不该绕一圈注册表，
//      否则容易写出递归或依赖初始化顺序的代码；
//   2. 各 GL*.cpp 原来的工厂定义改名为这里的内部函数，旧文件其余实现保持不动。
namespace gl {

[[nodiscard]] std::unique_ptr<IDevice> CreateDevice();
[[nodiscard]] std::shared_ptr<ITexture> CreateTexture(const Image& image, const TextureDesc& desc);
[[nodiscard]] std::shared_ptr<ITexture> CreateEmptyTexture(int width, int height,
                                                           const TextureDesc& desc);
[[nodiscard]] std::unique_ptr<IShader> CreateShader(const ShaderSource& source);
[[nodiscard]] std::unique_ptr<IFramebuffer> CreateFramebuffer(const FramebufferDesc& desc);
[[nodiscard]] std::unique_ptr<IPresenter> CreatePresenter();
[[nodiscard]] std::unique_ptr<IRenderer2D> CreateRenderer2D(const ShaderSource& spriteShader);
[[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(
    const ShaderSource& meshShader, const ShaderSource* instancedShader,
    const ShaderSource* shadowDepthShader = nullptr,
    const ShaderSource* shadowDebugShader = nullptr,
    const Renderer3DPostShaders* postShaders = nullptr);
[[nodiscard]] std::shared_ptr<IVertexBuffer> CreateVertexBuffer(BufferUsage usage);
[[nodiscard]] std::shared_ptr<IIndexBuffer> CreateIndexBuffer(BufferUsage usage);
[[nodiscard]] std::shared_ptr<IVertexArray> CreateVertexArray();
[[nodiscard]] std::shared_ptr<IUniformBuffer> CreateUniformBuffer(u32 sizeBytes, BufferUsage usage);

} // namespace gl

} // namespace gs
