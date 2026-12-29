#pragma once

// ---- WorldLayout（M16.1 世界数据地基）--------------------------------------
// 世界分块的唯一坐标口径：cell 是唯一的切分单位（加载 / 序列化 / 挂载 / 脏区 / 剔除共用）。
//
// 口径（评审冻结，2026-12-28）：
//   - 世界平面为 XZ（Y 轴朝上）：cell 网格 x ↔ 世界 X，cell 网格 y ↔ 世界 Z；
//     即 CellCoord 的 y 是"世界第二轴"，不是 3D 的竖直轴；
//   - cell 边长 kWorldCellSize = 16 m：验收世界 8×8 = 128 m，TerrainFixture 64 m 恰跨 4×4 cell；
//   - 格索引 = floor(world / cellSize)，负数向 -inf 取整（-0.1 m 属 cell -1，不属 0）；
//   - 放大世界只改这里的常量，不改 .world / .gsc 格式（两者均显式记录/校验 cellSize）；
//   - M17 地形 tile/chunk、M18 散布分片、M19 烘焙产物全部挂在本网格上，不得另立第二套网格
//     （关系表见 log/地形世界分块和流送处理.md §2.2）。

#include <cstddef>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs {

// cell 边长（米）。M16 验收口径；放大尺度只改这里（格式以整数格坐标表达，不受影响）。
inline constexpr float kWorldCellSize = 16.0f;

// ---- 地形 tile 口径（M17.0 冻结，与 cell 同一网格）---------------------------
// 1 terrain tile = 1 cell = 16 m；顶点间距 1 m ⇒ 每 tile 17×17 顶点（16×16 quad）。
// 17 为奇数，保证 tile 正中心存在顶点（压平/复制笔刷对齐基准）。仅地形使用，不改 M16 的
// cell/chunk 划分；注意与 TerrainFixture 的整幅夹具网格（kTerrainGridSize=512）区分。
inline constexpr float kTerrainVertexPitch = 1.0f;
inline constexpr int kTerrainGrid = 17;
inline constexpr int kTerrainCellQuads = kTerrainGrid - 1;
inline constexpr std::size_t kTerrainTileVertices =
    static_cast<std::size_t>(kTerrainGrid) * static_cast<std::size_t>(kTerrainGrid);

// cell 坐标可表示范围（±2^20 格 ≈ ±16,777 km）：换算时做防溢出钳制，远超验收世界尺度。
inline constexpr int kWorldCellCoordLimit = 1 << 20;

// 单个格坐标（x = 世界 X 轴格号，y = 世界 Z 轴格号）。
struct CellCoord {
    int x = 0;
    int y = 0;
};

[[nodiscard]] constexpr bool operator==(const CellCoord& a, const CellCoord& b) noexcept {
    return a.x == b.x && a.y == b.y;
}

[[nodiscard]] constexpr bool operator!=(const CellCoord& a, const CellCoord& b) noexcept {
    return !(a == b);
}

// 规范排序键：先 y（行）后 x（列）——.world 清单的确定性输出与后续网格遍历共用。
[[nodiscard]] constexpr bool operator<(const CellCoord& a, const CellCoord& b) noexcept {
    return a.y != b.y ? a.y < b.y : a.x < b.x;
}

// CellCoord 哈希（供后续 schedular 的 coord→state 表使用）。
struct CellCoordHash {
    [[nodiscard]] std::size_t operator()(const CellCoord& c) const noexcept {
        u64 h = (static_cast<u64>(static_cast<u32>(c.x)) << 32) |
                static_cast<u64>(static_cast<u32>(c.y));
        h += 0x9E3779B97F4A7C15ull;
        h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
        h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
        return static_cast<std::size_t>(h ^ (h >> 31));
    }
};

// 单轴世界坐标（米）→ cell 索引：floor(world / kWorldCellSize)。
//  NaN → 0（视为原点格）；超界按 ±kWorldCellCoordLimit 钳制；负数正确向下取整。
[[nodiscard]] constexpr int WorldAxisToCell(float world) noexcept {
    const float scaled = world / kWorldCellSize;
    if (!(scaled == scaled)) { // NaN
        return 0;
    }
    if (scaled <= -static_cast<float>(kWorldCellCoordLimit)) {
        return -kWorldCellCoordLimit;
    }
    if (scaled >= static_cast<float>(kWorldCellCoordLimit)) {
        return kWorldCellCoordLimit;
    }
    const int truncated = static_cast<int>(scaled); // 向零截断
    // 负数非整数：截断向零，需再退一格才是 floor。
    return (scaled < 0.0f && static_cast<float>(truncated) != scaled) ? truncated - 1 : truncated;
}

// XZ 平面坐标 → cell。
[[nodiscard]] constexpr CellCoord WorldToCell(float worldX, float worldZ) noexcept {
    return CellCoord{WorldAxisToCell(worldX), WorldAxisToCell(worldZ)};
}

// 3D 位置 → cell：只取 X/Z（Y 轴不参与分块，cell 是无限高的柱）。
[[nodiscard]] constexpr CellCoord WorldToCell(const glm::vec3& world) noexcept {
    return WorldToCell(world.x, world.z);
}

// cell 最小角（西南角，XZ 平面原点）的世界坐标；Y 恒 0。
[[nodiscard]] constexpr glm::vec3 CellOrigin(const CellCoord& cell) noexcept {
    return glm::vec3{static_cast<float>(cell.x) * kWorldCellSize, 0.0f,
                     static_cast<float>(cell.y) * kWorldCellSize};
}

// cell 的 XZ 包围盒（世界坐标，米）：x = 世界 X，y = 世界 Z。
[[nodiscard]] constexpr glm::vec2 CellMinXZ(const CellCoord& cell) noexcept {
    return glm::vec2{static_cast<float>(cell.x) * kWorldCellSize,
                     static_cast<float>(cell.y) * kWorldCellSize};
}

[[nodiscard]] constexpr glm::vec2 CellMaxXZ(const CellCoord& cell) noexcept {
    return glm::vec2{(static_cast<float>(cell.x) + 1.0f) * kWorldCellSize,
                     (static_cast<float>(cell.y) + 1.0f) * kWorldCellSize};
}

// 切比雪夫环距离（流送环半径口径：loadRadius = 3 即 7×7 方块）。溢出安全。
[[nodiscard]] constexpr int CellRingDistance(const CellCoord& a, const CellCoord& b) noexcept {
    const long long dx = static_cast<long long>(a.x) - static_cast<long long>(b.x);
    const long long dy = static_cast<long long>(a.y) - static_cast<long long>(b.y);
    const long long ax = dx < 0 ? -dx : dx;
    const long long ay = dy < 0 ? -dy : dy;
    return static_cast<int>(ax > ay ? ax : ay);
}

// ---- R2 地形格偏移坐标派生（唯一入口）---------------------------------------
// cell + gridOffset（i32 格偏移，防溢出钳制到 ±kWorldCellCoordLimit）。
[[nodiscard]] constexpr CellCoord OffsetCell(const CellCoord& cell,
                                             const CellCoord& gridOffset) noexcept {
    const long long x = static_cast<long long>(cell.x) + static_cast<long long>(gridOffset.x);
    const long long y = static_cast<long long>(cell.y) + static_cast<long long>(gridOffset.y);
    const long long limit = kWorldCellCoordLimit;
    const auto clamp = [limit](long long v) noexcept -> int {
        if (v < -limit) {
            return -static_cast<int>(limit);
        }
        if (v > limit) {
            return static_cast<int>(limit);
        }
        return static_cast<int>(v);
    };
    return CellCoord{clamp(x), clamp(y)};
}

// tile（资产格号 cell）在给定 gridOffset 下的世界最小角（西南角，Y 恒 0）。
// gridOffset = (0,0) 时与 CellOrigin(cell) 逐位一致（默认口径不变）。
[[nodiscard]] constexpr glm::vec3 TileWorldOrigin(const CellCoord& cell,
                                                  const CellCoord& gridOffset) noexcept {
    return CellOrigin(OffsetCell(cell, gridOffset));
}

// 世界 XZ → 资产格号（CellOrigin(cell + gridOffset) 的反算）；gridOffset=(0,0) 与 WorldToCell 一致。
[[nodiscard]] constexpr CellCoord WorldToTileCell(float worldX, float worldZ,
                                                  const CellCoord& gridOffset) noexcept {
    const CellCoord world = WorldToCell(worldX, worldZ);
    return CellCoord{world.x - gridOffset.x, world.y - gridOffset.y};
}

// ---- 编译期断言：M16 口径冻结（改动常量/换算逻辑会在此直接编译失败）----
static_assert(kWorldCellSize == 16.0f, "M16 冻结口径：cell 边长 16 m");
static_assert(WorldAxisToCell(0.0f) == 0);
static_assert(WorldAxisToCell(15.999f) == 0);
static_assert(WorldAxisToCell(16.0f) == 1);
static_assert(WorldAxisToCell(-0.001f) == -1);
static_assert(WorldAxisToCell(-16.0f) == -1);
static_assert(WorldAxisToCell(-16.001f) == -2);
static_assert(WorldAxisToCell(64.0f) == 4);
static_assert(WorldToCell(-32.0f, 32.0f) == CellCoord{-2, 2});
static_assert(CellOrigin(CellCoord{-1, 2}).x == -16.0f);
static_assert(CellOrigin(CellCoord{-1, 2}).z == 32.0f);
static_assert(CellMinXZ(CellCoord{1, 2}).x == 16.0f);
static_assert(CellMaxXZ(CellCoord{1, 2}).y == 48.0f);
static_assert(CellRingDistance(CellCoord{0, 0}, CellCoord{3, -4}) == 4);

// ---- 编译期断言：M17.0 地形 tile 口径冻结 ----
static_assert(kTerrainVertexPitch == 1.0f, "M17 冻结口径：地形顶点间距 1 m");
static_assert(kTerrainGrid == 17, "M17 冻结口径：每 tile 17×17 顶点");
static_assert(kTerrainGrid % 2 == 1, "17 为奇数：tile 正中心 (8,8) 必须有顶点");
static_assert(kTerrainCellQuads == 16 && kTerrainTileVertices == 289u,
              "M17 冻结口径：每 tile 16×16 quad / 289 顶点");
static_assert(static_cast<float>(kTerrainCellQuads) * kTerrainVertexPitch == kWorldCellSize,
              "M17 冻结口径：1 tile = 1 cell（顶点间距 × quad 数 = cell 边长 16 m）");

} // namespace gs
