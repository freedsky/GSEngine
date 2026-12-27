#pragma once

// VK 图形管线缓存的容量 / LRU 逐出策略（M15.4.1）：纯 CPU，可无头单测。
//
// 渲染器为每条缓存项记录 lastUse（单调递增的访问时钟），超限时选 lastUse 最小者逐出。
// 默认上限 256（方案 §8：key 只含 pass / 格式 / 实例化 / 管线状态，LRU 上限 256 + 逐出日志）。
// GL 直接设置状态机、没有管线对象，不参与此缓存。

#include <cstddef>

#include "core/Types.h"

namespace gs {

inline constexpr std::size_t kMaxCachedPipelines = 256;

// FindLeastRecentlyUsed 的「无条目可逐出」返回值。
inline constexpr std::size_t kNoPipelineEviction = static_cast<std::size_t>(-1);

// 返回最久未被使用的条目下标（lastUse 最小；相同时间戳取下标最小者保证确定性）。
// lastUse 为空返回 kNoPipelineEviction。
[[nodiscard]] inline std::size_t FindLeastRecentlyUsed(const std::vector<u64>& lastUse) noexcept {
    if (lastUse.empty()) {
        return kNoPipelineEviction;
    }
    std::size_t best = 0;
    for (std::size_t i = 1; i < lastUse.size(); ++i) {
        if (lastUse[i] < lastUse[best]) {
            best = i;
        }
    }
    return best;
}

} // namespace gs
