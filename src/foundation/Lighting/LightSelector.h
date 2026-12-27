#pragma once

// LightSelector（M15.2）：每帧可见光筛选 + per-object 前 K 选光服务入口。
//
// 分层：foundation 层纯 CPU 服务，不建 GPU 资源、不 include 渲染后端；
// 实际算法在 render/LightSelection.h（渲染器合批时也要直接调用，避免 render 反向依赖 foundation）。
//
// 口径：
//   - 光库 = LightingAssembler 装配的 LightStack.local（最多 64 盏，按创建序稳定排列）；
//   - 宇宙位置无关相机：per-object 选光只看物体位置与光参数，相机微移不换光；
//   - K：GL 固定 3；VK 由设备能力探测（4..7）；调用方传入后端上限，0 = 不限制到上限。
#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/LightSelection.h"

namespace gs {

class LightSelector {
public:
    [[nodiscard]] static LightSelection SelectForPoint(const LightStack& stack,
                                                       const glm::vec3& objectPosition,
                                                       const glm::vec3& cameraPosition,
                                                       u32 maxLights);

    // 把运行时覆盖值/0(默认) 映射成实际生效的 K：0 → backendMax，非 0 钳制到 [1, backendMax]。
    [[nodiscard]] static u32 ResolveBudget(u32 requested, u32 backendMax) noexcept;
};

} // namespace gs
