#pragma once

// Vulkan 2D 渲染器工厂（实现类在 .cpp 内部）。
// 管线按"当前 render pass + 颜色格式"缓存：离屏 FBO（R8G8B8A8）与交换链直渲（B8G8R8A8）
// 各需要一条管线；着色器只提供模块与管线布局，不持有管线。

#include <memory>

#include "render/backend/vk/VKCommon.h"

namespace gs {

class IRenderer2D;
struct ShaderSource;

namespace vk {

class VKContext;
class VKDevice;

[[nodiscard]] std::unique_ptr<IRenderer2D> CreateRenderer2D(VKContext& context, VKDevice& device,
                                                             const ShaderSource& spriteShader);

} // namespace vk
} // namespace gs
