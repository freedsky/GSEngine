#pragma once

// Vulkan 3D 渲染器工厂（实现类在 .cpp 内部）。
// 管线按"当前 render pass + 颜色格式"缓存（与 VKRenderer2D 各自独立缓存，互不影响）：
// 带深度的离屏 pass 与交换链默认 pass 句柄不同，天然分开。

#include <memory>

#include "render/backend/vk/VKCommon.h"

namespace gs {

class IRenderer3D;
struct ShaderSource;
struct Renderer3DPostShaders;

namespace vk {

class VKContext;
class VKDevice;

[[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(
    VKContext& context, VKDevice& device, const ShaderSource& meshShader,
    const ShaderSource* instancedShader, const ShaderSource* shadowDepthShader = nullptr,
    const ShaderSource* shadowDebugShader = nullptr,
    const Renderer3DPostShaders* postShaders = nullptr);

} // namespace vk
} // namespace gs
