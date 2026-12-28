#pragma once

// ---- TerrainPatch（M16.3 夹具地形进 cell 的 TERRAIN 段格式）--------------------
// 把 TerrainFixture 的 512² 顶点/64 m 整幅网格按 16 m cell 切成 patch：
//   - 归属规则：每个四边形（quad）按质心（double 精度）所属 cell 归属，整 quad 不可拆；
//     一个 cell 内被归属的 quad 在全局网格上必然构成连续行列矩形，patches 为子网格；
//   - 顶点共享：patch 顶点网格取「其全部 quad 的行列包围盒 + 1」，相邻 patch 在边界
//     共享一整行/列顶点（同位置、同高度，重复存储于各自段内）；
//   - 段负载（TERRAIN 段）：u16 version=1 / u16 flags=0 / u16 globalGridSize /
//     u16 startCol / u16 startRow / u16 cols / u16 rows / u16 reserved=0 /
//     f32 extent / f32 tint[4] / u8 receiveLight / u8 pad[3] / u32 textureLen /
//     texturePath UTF-8 字节 / cols*rows 个 f32 高度（行主序：row→Z，col→X）。
//     固定头 44 字节，负载尾部必须恰好是 heights，不接受多余字节。
//   - 构网（MakeTerrainPatchMeshData）：顶点位置/法线/UV 与整幅 MakeTerrainMeshData
//     在对应全局 (col,row) 上**逐位一致**（共用 TerrainGridXZ + TerrainNormal）。
//     顶点**直接存世界坐标**、实体恒等变换（cell 根在原点）：若改为 cell 局部坐标 +
//     实体平移，GPU 的 local+origin 浮点舍入会引入 1 ulp 差异，破坏 rendercheck 逐位红线。
//
// 本头只依赖 foundation/render(MeshData)/core，不做 IO；段编解码纯字节（无异常）。

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/World/WorldLayout.h"
#include "render/Mesh.h"

namespace gs {

struct TerrainPatchMaterial {
    std::string texturePath;         // 相对资源根或空（空 = 无贴图，1×1 白 × tint）
    glm::vec4 tint{0.42f, 0.5f, 0.33f, 1.0f}; // 与 demo_lighting 地形夹具默认色一致
    bool receiveLight = true;
};

struct TerrainPatch {
    static constexpr u16 kVersion = 1;
    static constexpr usize kHeaderSize = 44; // 固定头（不含 texturePath 与 heights）

    u16 globalGridSize = 512; // 原网格每边顶点数（N，网格全局行列基准）
    u16 startCol = 0;         // 本 patch 顶点网格起点（全局列）
    u16 startRow = 0;         // 本 patch 顶点网格起点（全局行）
    u16 cols = 0;             // 本 patch 列数（≥2）
    u16 rows = 0;             // 本 patch 行数（≥2）
    float extent = 64.0f;     // 原网格世界边长（米，居中于原点）
    TerrainPatchMaterial material;
    std::vector<float> heights; // cols*rows，行主序：row→Z，col→X

    [[nodiscard]] bool HasValidShape() const noexcept;
};

// patch 及其所属 cell。
struct TerrainPatchCell {
    CellCoord coord{};
    TerrainPatch patch;
};

// 将 TerrainFixture 512²/64 m 整幅网格按 16 m cell 切分为 patch（按 cell (y,x) 排序）。
// 覆盖范围 = 夹具定义域 [-32,32]² 对应的 4×4 cell（x,y ∈ [-2,1]）。
[[nodiscard]] std::vector<TerrainPatchCell> SplitTerrainFixtureIntoPatches(
    const TerrainPatchMaterial& material = {});

// TERRAIN 段负载编码（规范字节流，确定性）。patch 形状/数值非法 → 记录 GS_LOG_ERROR 返回空。
[[nodiscard]] std::vector<u8> EncodeTerrainPatch(const TerrainPatch& patch);

// TERRAIN 段负载解码。失败返回 false，记录 GS_LOG_ERROR，写 error，out 保持原样。
[[nodiscard]] bool DecodeTerrainPatch(const u8* data, usize size, TerrainPatch& out,
                                      std::string* error = nullptr);
[[nodiscard]] bool DecodeTerrainPatch(const std::vector<u8>& bytes, TerrainPatch& out,
                                      std::string* error = nullptr);

// patch → CPU 网格（世界坐标顶点 + 局部索引；逆时针绕序，+Y 向上）。
[[nodiscard]] MeshData MakeTerrainPatchMeshData(const TerrainPatch& patch);

} // namespace gs
