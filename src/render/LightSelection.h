#pragma once

// 逐物体/逐批本地光选择（M15.2，render 层纯 CPU 数据算法）。
//
// 为什么放在 render 而不是 foundation：GL/VK 渲染器在合批时需要直接调用同一套选光算法，
// 而依赖方向只允许 foundation → render，render 不能 include foundation。
// foundation/Lighting/LightSelector 是对外服务封装（无头单测与上层使用的入口）。
//
// 口径（docs/光照渲染系统方案计划书.md §1.2 / M15.2）：
//   - 静态光库在 LightStack.local（最多 64 盏），太阳常驻不参与选择；
//   - 重要度 = 强度 × 距离衰减 × 类型权重；只统计落在射程内（dist < range）的灯；
//       距离衰减与着色器一致：att = clamp(1 - dist/range, 0, 1)^2；
//       类型权重：Spot = 1.5、Point = 1.0（聚光更定向，优先保留）；
//   - 取前 K 盏（K 由后端能力决定：GL=3，VK 探测 4..7，渲染器可按 [1, K] 运行时覆盖）；
//   - tie-break（比分相同）：importantBias 大者优先 → 库下标小者优先（库按创建序稳定排序）；
//   - 稳定性：输入只有物体位置与光库，不含相机位置/朝向——相机微移不会换光；
//     score 只依赖每帧不变的世界位置与光参数，不会出现帧间抖动。

#include <algorithm>
#include <array>
#include <cmath>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/LightData.h"

namespace gs {

struct LightSelection {
    std::array<u16, kMaxSelectedLights> indices{}; // 指向 LightStack.local 的下标
    u32 count = 0;                                 // 实际选中的灯数（<= K）

    [[nodiscard]] bool operator==(const LightSelection& other) const noexcept {
        return count == other.count && indices == other.indices;
    }
    [[nodiscard]] bool operator!=(const LightSelection& other) const noexcept {
        return !(*this == other);
    }
};

// 类型权重（选光重要度用，与光强/距离无关）。
inline constexpr float kSpotSelectWeight = 1.5f;
inline constexpr float kPointSelectWeight = 1.0f;

[[nodiscard]] inline LightSelection SelectLocalLights(const LightStack& stack,
                                                      const glm::vec3& objectPosition,
                                                      u32 maxLights) {
    LightSelection result;
    if (!stack.stackEnabled || maxLights == 0) {
        return result;
    }
    const u32 budget = std::min(maxLights, kMaxSelectedLights);
    const u32 libraryCount = std::min(stack.localCount, kMaxLocalLights);

    struct Candidate {
        float score = 0.0f;
        int bias = 0;
        u32 index = 0;
    };
    std::array<Candidate, kMaxLocalLights> candidates{};
    u32 candidateCount = 0;

    for (u32 i = 0; i < libraryCount; ++i) {
        const LightData& light = stack.local[i];
        const LightType type = light.Type();
        if (type != LightType::Point && type != LightType::Spot) {
            continue;
        }
        const float intensity = light.Intensity();
        const float range = light.Range();
        if (!(intensity > 0.0f) || !(range > 0.0f) || !std::isfinite(intensity) ||
            !std::isfinite(range)) {
            continue;
        }
        const float distance = glm::length(light.Position() - objectPosition);
        if (!(distance < range)) {
            continue; // 射程外，衰减为 0
        }
        float attenuation = 1.0f - distance / range;
        attenuation *= attenuation;
        const float typeWeight = (type == LightType::Spot) ? kSpotSelectWeight : kPointSelectWeight;
        const float score = intensity * attenuation * typeWeight;
        if (!(score > 0.0f) || !std::isfinite(score)) {
            continue;
        }
        candidates[candidateCount++] = Candidate{score, light.ImportanceBias(), i};
    }

    std::stable_sort(candidates.begin(), candidates.begin() + candidateCount,
                     [](const Candidate& a, const Candidate& b) {
                         if (a.score != b.score) {
                             return a.score > b.score;
                         }
                         if (a.bias != b.bias) {
                             return a.bias > b.bias;
                         }
                         return a.index < b.index;
                     });

    result.count = std::min(candidateCount, budget);
    for (u32 i = 0; i < result.count; ++i) {
        result.indices[i] = static_cast<u16>(candidates[i].index);
    }
    return result;
}

} // namespace gs
