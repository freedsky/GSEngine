#pragma once

// ---- TerrainTileData（M17.1 地形数据 v2）------------------------------------
// 自包含地形 tile：1 tile = 1 cell = 16 m，17×17 顶点（间距 kTerrainVertexPitch=1 m）。
// 行主序：row→+Z，col→+X；顶点 (col,row) 的世界 XZ = CellOrigin(cell) + (col,row) * pitch，
// 最外列/行正落在 cell 边界（相邻 tile 重复存储边界顶点，编辑保证同一世界坐标高度逐位相等）。
//
// 数据布局（对应 GSCP TERRAIN 段 v2，见 TerrainCodec）：
//   - heights：17² 个 f32（米），行主序；
//   - weights：17²×4 个 u8，每顶点依次 4 层权重（和 ≤255；未用层必须为 0）；
//   - layers：≤4 层材质（贴图路径 + uvScale）；layerCount=0 表示无权重材质；
//   - tint / receiveLight 继承 v1 材质底色与受光开关。
//
// 本头只依赖 foundation/core/render(MeshData)，不做 IO；纯值语义，可无头单测。

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/World/WorldLayout.h"
#include "render/Mesh.h"

namespace gs {

inline constexpr int kTerrainTileGrid = kTerrainGrid; // 17
inline constexpr int kTerrainTileCells = kTerrainCellQuads; // 16
inline constexpr std::size_t kTerrainTileHeightCount = kTerrainTileVertices; // 289
inline constexpr std::size_t kTerrainTileWeightCount = 4u * kTerrainTileVertices; // 1156
// R2 验收修复：单片地形 / 组件范围 / 资产范围单轴 tile 数上限（创建弹窗与检视面板同一口径，
// 资产加载与扩容校验同值）。防误输入超大范围导致 EnsureRange 海量填平与驻留调度卡死；
// 64×64 = 4096 tile（1 km²）已远超验收世界（最大 16×16 tile）。
inline constexpr int kTerrainMaxTilesPerAxis = 64;

// ---- M17.3 地形笔刷 ----
enum class BrushType : u8 {
    Raise = 0, // 抬升
    Lower = 1, // 降低
    Smooth = 2, // 平滑（向 4 邻平均收敛）
    Flatten = 3, // 压平（向目标高度收敛）
    PaintLayer = 4, // M17.4：绘制层（软边权重写入 + 4 层归一化）
};

// 平滑衰减：中心 1，随距离单调降至半径处 0（smoothstep：1 - t²(3-2t)）。
// radius<=0 / 非有限参数 / 非有限距离返回 0。
[[nodiscard]] float TerrainBrushFalloff(float distance, float radius) noexcept;

// 单顶点高度步进（TerrainTileData::ApplyBrush 与编辑器跨 tile 唯一顶点写回共用同一公式）。
// falloff<=0 / 非有限 strength、dt 时不改变 height（逐位返回原值）。
// Raise/Lower 使用 ±strength*dt*falloff；Smooth/Flatten 以 alpha=clamp(strength*dt*falloff,0,1)
// 向 neighborAverage / flattenTarget 插值。
[[nodiscard]] float ApplyTerrainBrushToHeight(BrushType type, float height, float neighborAverage,
                                               float falloff, float strength, float dt,
                                               float flattenTarget) noexcept;

// 中文笔刷名（日志/UI）。
[[nodiscard]] const char* TerrainBrushTypeName(BrushType type) noexcept;

struct TerrainLayer {
    std::string texturePath; // 相对资源根或空（空 = 无贴图，1×1 白 × tint）
    float uvScale = 8.0f;    // 权重层平铺倍率（未用层序列化为 0）

    [[nodiscard]] bool operator==(const TerrainLayer& other) const noexcept;
    [[nodiscard]] bool operator!=(const TerrainLayer& other) const noexcept {
        return !(*this == other);
    }
};

struct TerrainTileData {
    static constexpr int kGrid = kTerrainTileGrid;

    CellCoord cell{};
    std::array<float, kTerrainTileHeightCount> heights{}; // 行主序 row→Z, col→X，米
    std::array<u8, kTerrainTileWeightCount> weights{};   // 每顶点 4 层权重（和 ≤255）
    std::array<TerrainLayer, 4> layers{};
    u8 layerCount = 0; // 0..4；未用层权重恒 0
    glm::vec4 tint{0.42f, 0.5f, 0.33f, 1.0f}; // 继承 v1 材质底色
    bool receiveLight = true;                 // 继承 v1

    // 逐字段判等（浮点按位比较；layers 只比较 [0, layerCount)，未用层不参与）。
    [[nodiscard]] bool operator==(const TerrainTileData& other) const noexcept;
    [[nodiscard]] bool operator!=(const TerrainTileData& other) const noexcept {
        return !(*this == other);
    }

    // 双线性插值：仅 [cellOrigin, cellOrigin+16]² 闭域内返回 true 并写 outHeight；
    // 域外（含 NaN）返回 false 且不改写 outHeight。
    [[nodiscard]] bool SampleHeight(float worldX, float worldZ, float& outHeight,
                                   const CellCoord& gridOffset = {}) const noexcept;

    // 在本 tile 上应用一笔笔刷（单 tile 语义，供无头单测与单 tile 工具用）：
    // 仅写入距 (cx,cz) 不超过 radius 的顶点；半径外及无效参数逐位不变。
    // Smooth 的邻居取本 tile 内 4 邻（边界缺失方向回落自身），基于应用前快照避免顺序依赖；
    // Flatten 目标高度取 (cx,cz) 钳制到本 tile 闭域的采样值。
    void ApplyBrush(BrushType type, float cx, float cz, float radius, float strength, float dt,
                    const CellCoord& gridOffset = {}) noexcept;

    // 将 (worldX,worldZ) 钳制到本 tile 闭域采样出的高度作为目标，按半径衰减（全权重）压平本 tile。
    void FlattenTo(float worldX, float worldZ, float radius,
                   const CellCoord& gridOffset = {}) noexcept;
};

// R2 验收修复：相邻 tile 边界内侧高度采样（跨 tile 连续法线用；索引为 17 顶点网格的边坐标）。
// 每个边方向按 3 个 LOD 级（stride 1/2/4 m）各存一组：邻居越过共享边界向内的采样
//   left  = 邻居 cell.x-1 的 col 16-stride；right = 邻居 cell.x+1 的 col stride；
//   top   = 邻居 cell.y-1 的 row 16-stride；bottom = 邻居 cell.y+1 的 row stride。
// 共享边界顶点本身与两侧高度相同，中心差分必须取两侧各自的内点才连续。
// 未提供邻居（has*=false）时该边退回本 tile 单侧差分（与历史行为一致）。
inline constexpr int kTerrainEdgeLodLevels = 3;
struct TerrainEdgeHeights {
    bool hasLeft = false;   // cell.x-1 邻居
    bool hasRight = false;  // cell.x+1 邻居
    bool hasTop = false;    // cell.y-1 邻居
    bool hasBottom = false; // cell.y+1 邻居
    std::array<std::array<float, kTerrainTileGrid>, kTerrainEdgeLodLevels> left{};
    std::array<std::array<float, kTerrainTileGrid>, kTerrainEdgeLodLevels> right{};
    std::array<std::array<float, kTerrainTileGrid>, kTerrainEdgeLodLevels> top{};
    std::array<std::array<float, kTerrainTileGrid>, kTerrainEdgeLodLevels> bottom{};
};

// tile → CPU 网格（世界坐标顶点 + 局部索引；逆时针绕序，+Y 向上）。
// 顶点位置/高度恒等位于 CellOrigin + (col,row)*pitch；UV 为 tile 局部 0..1；
// 法线由高度场差分得到（内部中心差分；边界优先用邻居边界高度做中心差分，缺邻居时单侧差分）。
[[nodiscard]] MeshData MakeTerrainTileMeshData(const TerrainTileData& tile,
                                                const CellCoord& gridOffset = {},
                                                const TerrainEdgeHeights* edges = nullptr);

} // namespace gs
