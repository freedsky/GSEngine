#pragma once

// 半透明队列的 CPU 侧排序（M15.4.3）：纯函数，不依赖 GPU / 后端，可无头单测。
//
// 排序口径（与 log/光照渲染系统.md M15.4 记录一致）：
//   - 视空间深度 = 物体原点（model 的平移列）经视图矩阵变换后的 -z（相机看向 -Z，越大越远）；
//   - 远 → 近绘制（先画远的，近的后混合上去）；
//   - 深度相同按提交序 sequence 升序（稳定 tie-break，保证帧间一致不漏帧闪烁）。

#include <algorithm>
#include <vector>

#include <glm/glm.hpp>

#include "render/InstanceBatch.h"

namespace gs {

// 单个世界位置在当前视图矩阵下的视空间深度（越大越远）。
[[nodiscard]] inline float ViewSpaceDepth(const glm::mat4& view,
                                          const glm::vec3& worldPos) noexcept {
    const glm::vec4 viewPos = view * glm::vec4(worldPos, 1.0f);
    return -viewPos.z;
}

// 原地按视深度降序排序（远 → 近）；视深度相同按 sequence 升序。
inline void SortTranslucentByViewDepth(std::vector<PendingMeshDraw>& draws,
                                       const glm::mat4& view) {
    std::stable_sort(draws.begin(), draws.end(),
                     [&view](const PendingMeshDraw& a, const PendingMeshDraw& b) {
                         const glm::vec3 pa{a.model[3].x, a.model[3].y, a.model[3].z};
                         const glm::vec3 pb{b.model[3].x, b.model[3].y, b.model[3].z};
                         const float da = ViewSpaceDepth(view, pa);
                         const float db = ViewSpaceDepth(view, pb);
                         if (da != db) {
                             return da > db; // 远 → 近
                         }
                         return a.sequence < b.sequence;
                     });
}

} // namespace gs
