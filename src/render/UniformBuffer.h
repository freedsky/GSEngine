#pragma once

// 全局/帧级 uniform 块缓冲（UBO，M15.0）。
//
// 为什么需要它：光照数据（LightStack）必须每帧整块上传一次、所有 3D 物体共享，
// 不能走逐物体 push constant / 逐物体 SetVec4——那会把带宽打爆，也会撞上
// Vulkan 的 push constant 预算上限。UBO 是 GL 3.3 Core 与 Vulkan 1.2 都原生
// 提供的最小公共分母（GL：glBindBufferBase；VK：descriptor set + UNIFORM_BUFFER）。
//
// 接口语义：
//   - CreateUniformBuffer(sizeBytes, usage)：创建指定字节大小的 UBO；
//     Dynamic 在 Vulkan 侧按帧槽各持一份映射缓冲（CPU 最多领先 GPU 一帧），
//     GL 侧单份直接 glBufferSubData；
//   - SetData(data, sizeBytes)：整块覆盖（sizeBytes 不得超过创建时的大小）；
//   - Bind(binding)：GL 侧 glBindBufferBase(GL_UNIFORM_BUFFER, binding)；
//     Vulkan 侧为空操作（描述符集由渲染器按 set 绑定）；
//   - NativeDescriptorSet()：Vulkan 返回当前帧槽对应的描述符集句柄，GL 恒 0。
//
// 生命周期：shared_ptr 持有；UBO 必须在图形后端销毁之前释放（与纹理/网格一致）。

#include <cstddef>
#include <memory>

#include "core/Types.h"
#include "render/Buffer.h" // BufferUsage

namespace gs {

// 光照 UBO 在 GL 的 uniform block 绑定点 / VK 描述符集槽位（set 1 binding 0）。
inline constexpr u32 kLightingUniformBinding = 1;

class IUniformBuffer {
public:
    virtual ~IUniformBuffer() = default;

    IUniformBuffer(const IUniformBuffer&) = delete;
    IUniformBuffer& operator=(const IUniformBuffer&) = delete;

    // 整块写入数据。data 为空或 sizeBytes 超过容量时忽略并告警一次。
    virtual void SetData(const void* data, std::size_t sizeBytes) = 0;

    // GL：绑定到指定 binding；VK：空操作。
    virtual void Bind(u32 binding) const = 0;

    [[nodiscard]] virtual u32 Size() const noexcept = 0;
    [[nodiscard]] virtual bool IsValid() const noexcept = 0;

    // 读回 CPU（M15.0 单测用）：GL 走 glGetBufferSubData；VK 从当前映射槽 memcpy。
    // out 大小不足 / 对象无效返回 false。
    [[nodiscard]] virtual bool ReadBack(void* out, u32 sizeBytes) const { (void)out; (void)sizeBytes; return false; }

    // Vulkan：当前帧槽的 VkDescriptorSet（u64 存储避免泄漏 Vulkan 类型）；GL 返回 0。
    [[nodiscard]] virtual u64 NativeDescriptorSet() const noexcept { return 0; }

protected:
    IUniformBuffer() = default;
};

// 创建 UBO。失败返回 nullptr（原因写入日志）。
[[nodiscard]] std::shared_ptr<IUniformBuffer> CreateUniformBuffer(
    u32 sizeBytes, BufferUsage usage = BufferUsage::Dynamic);

} // namespace gs
