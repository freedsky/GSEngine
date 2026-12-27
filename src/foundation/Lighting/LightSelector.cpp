#include "foundation/Lighting/LightSelector.h"

#include <algorithm>

namespace gs {

LightSelection LightSelector::SelectForPoint(const LightStack& stack,
                                             const glm::vec3& objectPosition,
                                             const glm::vec3& cameraPosition,
                                             u32 maxLights) {
    // 相机位置故意不参与评分：per-object 选光对相机运动天然稳定（M15.2 稳定性口径）。
    (void)cameraPosition;
    return SelectLocalLights(stack, objectPosition, maxLights);
}

u32 LightSelector::ResolveBudget(u32 requested, u32 backendMax) noexcept {
    const u32 cap = std::min(backendMax, kMaxSelectedLights);
    if (requested == 0) {
        return cap;
    }
    return std::clamp(requested, 1u, std::max(cap, 1u));
}

} // namespace gs
