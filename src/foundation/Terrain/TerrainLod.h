#pragma once

// ---- TerrainLod（M17.2 地形 LOD 网格与选级）-----------------------------------
// 纯 CPU、后台线程安全的网格生成与选级规则：
//   - LOD 0/1/2 → 网格步长 1/2/4 m（16 可整除）：每边 n = 16/stride + 1（17/9/5）；
//     基础顶点 n²、基础索引 6(n-1)²；LOD0 基础网格与 MakeTerrainTileMeshData 逐位一致。
//   - 可选 skirt：沿外沿追加底部顶点（每侧 n，共 4n，顶部复用基础边界顶点），
//     索引 24(n-1)；只读本 tile 数据，不读邻居（无 neighborEdges 参数）。
//     skirtSides 位掩码可按边裁剪（bit0 −Z / bit1 +Z / bit2 −X / bit3 +X）；
//     默认 0xF 全四边。顶点数 = n² + 4n；索引数 = 6(n-1)² + 24(n-1)。
//     运行态只为与相邻驻留 tile 存在 LOD 级差的边附加 skirt（见 TerrainSystem），
//     因此全 LOD0 场景与 M17.1 网格逐位一致（默认 world_demo 哈希不漂移）。
//   - chunk = 2×2 tile（组号 floorDiv(cell, 2)，负 cell 正确）；组级 LOD 取组内 4 个
//     tile 相对锚点 cell 的最小切比雪夫环距离，按 TerrainLodConfig 阈值映射：
//     ring ≤ lod0MaxRing → LOD0，ring ≤ lod1MaxRing → LOD1，其余 → LOD2。
//     forceLod0=true 时全部 tile 强制 LOD0（--lod0）。
//
// 本头只依赖 foundation/core/render，不做 IO，可无头单测。

#include <cstddef>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/World/WorldLayout.h"

namespace gs {

inline constexpr int kTerrainLodLevelCount = 3;
static_assert(kTerrainEdgeLodLevels == kTerrainLodLevelCount,
              "TerrainEdgeHeights 的 LOD 采样层数必须与 LOD 级数一致");

struct TerrainMeshOptions {
    int lodLevel = 0;                     // 0/1/2 → stride 1/2/4
    bool includeSkirt = true;             // 是否追加 skirt
    u32 skirtSides = 0xFu;                // bit0 −Z / bit1 +Z / bit2 −X / bit3 +X
    float skirtDepth = kTerrainVertexPitch; // skirt 下沿深度（米，负值按 0）
    // R2 验收修复：相邻 tile 边界高度（跨 tile 连续法线）。默认全 false = 单侧差分历史行为。
    TerrainEdgeHeights edges{};
};

struct TerrainLodConfig {
    int lod0MaxRing = 1; // 组最小环 ≤ 此值 → LOD0
    int lod1MaxRing = 3; // 组最小环 ≤ 此值 → LOD1（> 则 LOD2）
    float skirtDepth = kTerrainVertexPitch;
    bool includeSkirt = true;
    bool forceLod0 = false; // 强制全部驻留 tile 使用 LOD0（--lod0）
    int maxUploadsPerFrame = 2; // TerrainSystem 每帧最多替换到 GPU 的网格数
};

// 2×2 地形 chunk 组坐标（floorDiv 语义，负 cell 正确）。
struct TerrainChunkCoord {
    int x = 0;
    int y = 0;
};

[[nodiscard]] constexpr bool operator==(const TerrainChunkCoord& a,
                                        const TerrainChunkCoord& b) noexcept {
    return a.x == b.x && a.y == b.y;
}
[[nodiscard]] constexpr bool operator!=(const TerrainChunkCoord& a,
                                        const TerrainChunkCoord& b) noexcept {
    return !(a == b);
}
[[nodiscard]] constexpr bool operator<(const TerrainChunkCoord& a,
                                       const TerrainChunkCoord& b) noexcept {
    return a.y != b.y ? a.y < b.y : a.x < b.x;
}

// 向下取整除以 2（负 cell 正确：-1 → -1，-2 → -1，-3 → -2）。
[[nodiscard]] constexpr int TerrainFloorDiv2(int value) noexcept {
    return value >= 0 ? value / 2 : -((1 - value) / 2);
}

[[nodiscard]] constexpr TerrainChunkCoord TerrainChunkOf(const CellCoord& cell) noexcept {
    return TerrainChunkCoord{TerrainFloorDiv2(cell.x), TerrainFloorDiv2(cell.y)};
}

[[nodiscard]] constexpr CellCoord TerrainChunkMinCell(const TerrainChunkCoord& chunk) noexcept {
    return CellCoord{chunk.x * 2, chunk.y * 2};
}

// 组内 4 个 tile 相对锚点 cell 的最小切比雪夫环距离。
[[nodiscard]] int TerrainChunkMinRing(const TerrainChunkCoord& chunk,
                                      const CellCoord& anchorCell) noexcept;

// 阈值规范化：lod0MaxRing ≥ 0，lod1MaxRing ≥ lod0MaxRing，skirtDepth 有限且 ≥ 0，
// maxUploadsPerFrame ≥ 1。
[[nodiscard]] TerrainLodConfig SanitizeTerrainLodConfig(TerrainLodConfig config) noexcept;

// 组级选级（0/1/2）。forceLod0 时恒 0。
[[nodiscard]] int TerrainChunkLod(const TerrainChunkCoord& chunk, const CellCoord& anchorCell,
                                  const TerrainLodConfig& config) noexcept;
// tile 选级 = 所属 chunk 组级选级。
[[nodiscard]] int TerrainLodForCell(const CellCoord& cell, const CellCoord& anchorCell,
                                    const TerrainLodConfig& config) noexcept;
// 相机世界位置（XZ → WorldToCell）作为锚点 cell 的选级。
[[nodiscard]] int TerrainLodForCamera(const CellCoord& cell, const glm::vec3& cameraPos,
                                      const TerrainLodConfig& config) noexcept;

[[nodiscard]] inline int TerrainLodStride(int lodLevel) noexcept {
    return 1 << (lodLevel <= 0 ? 0 : (lodLevel >= 2 ? 2 : lodLevel));
}
[[nodiscard]] inline int TerrainLodGridSize(int lodLevel) noexcept {
    return kTerrainCellQuads / TerrainLodStride(lodLevel) + 1;
}
[[nodiscard]] inline std::size_t TerrainLodBaseVertexCount(int lodLevel) noexcept {
    const std::size_t n = static_cast<std::size_t>(TerrainLodGridSize(lodLevel));
    return n * n;
}
[[nodiscard]] inline std::size_t TerrainLodBaseIndexCount(int lodLevel) noexcept {
    const std::size_t q = static_cast<std::size_t>(TerrainLodGridSize(lodLevel) - 1);
    return q * q * 6u;
}
[[nodiscard]] inline std::size_t TerrainLodSkirtVertexCount(int lodLevel,
                                                            bool includeSkirt = true) noexcept {
    return includeSkirt ? 4u * static_cast<std::size_t>(TerrainLodGridSize(lodLevel)) : 0u;
}
[[nodiscard]] inline std::size_t TerrainLodSkirtIndexCount(int lodLevel,
                                                           bool includeSkirt = true) noexcept {
    return includeSkirt
               ? 24u * static_cast<std::size_t>(TerrainLodGridSize(lodLevel) - 1)
               : 0u;
}

// tile → CPU 网格（世界坐标顶点 + 局部索引；逆时针绕序，+Y 向上）。
// LOD0 基础网格与 MakeTerrainTileMeshData 逐位一致；skirt 顶点/索引追加在基础段之后。
// 纯函数，可在后台线程调用。
[[nodiscard]] MeshData BuildTerrainMesh(const TerrainTileData& tile,
                                        const TerrainMeshOptions& options,
                                        const CellCoord& gridOffset = {});

// M17.5 物理碰撞网格：全分辨率（17×17 顶点 / 512 三角形，世界坐标，CCW +Y）。
// 独立于渲染 LOD 与 skirt；顶点位置与索引序列与 MakeTerrainTileMeshData 逐位一致，
// 相邻 tile 边界顶点逐位一致。供静态凹三角网格（Jolt MeshShape）导出。
struct TerrainCollisionMesh {
    std::vector<glm::vec3> vertices;
    std::vector<u32> indices;
};

[[nodiscard]] TerrainCollisionMesh BuildTerrainCollisionMesh(const TerrainTileData& tile,
                                                            const CellCoord& gridOffset = {});

} // namespace gs
