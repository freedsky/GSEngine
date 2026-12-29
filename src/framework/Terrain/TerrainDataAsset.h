#pragma once

// ---- TerrainDataAsset（R2.1 地形数据资产层）------------------------------------
// 资产目录结构（assets/terrains/<name>/）：
//   terrain.json   { "version":1, "name":"world_demo", "cellSize":16.0,
//                    "tileMin":{"x":-2,"y":-2}, "tileMax":{"x":1,"y":1} }
//   c_<x>_<y>.bin  每 tile 一个文件 = GSCP TERRAIN v2 段负载原样字节
//                  （TerrainCodec::EncodeTerrainTile / DecodeTerrainTile，不引入新字节格式）
//
// 纯值语义 + 文件 IO 的资产层（无头可测）：
//   - 懒读缓存：Tile(cell) 首次访问时读 bin 并解码；坏 json / 坏 bin 记 ERROR 并拒载（不崩）；
//   - 脏 tile 表：Edit/SetTile/EnsureRange 标脏；SaveDirty 只重写脏 tile（未脏 bin 字节与 mtime 不动）；
//   - EnsureRange 扩范围：新 tile 填平（高度 = fillHeight）；
//   - Create 新建：写 terrain.json + 全量平地 tile bin（新建地形 / terrain.create 工具共用）。

#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/World/WorldLayout.h"

namespace gs {

inline constexpr int kTerrainAssetVersion = 1;

struct TerrainAssetMeta {
    int version = kTerrainAssetVersion;
    std::string name;
    float cellSize = kWorldCellSize;
    CellCoord tileMin{0, 0};
    CellCoord tileMax{0, 0};
};

class TerrainDataAsset {
public:
    TerrainDataAsset() = default;

    TerrainDataAsset(const TerrainDataAsset&) = delete;
    TerrainDataAsset& operator=(const TerrainDataAsset&) = delete;

    // ---- 路径解析 ----
    // 相对路径优先按资源根（AssetPaths::PathOf）解析；绝对路径原样；末尾 '/'\ 归一化。
    [[nodiscard]] static std::string ResolveDir(const std::string& dir);
    [[nodiscard]] static std::string TileBinPath(const std::string& dir, const CellCoord& cell);
    // 平地 tile（cell 指定；height 全顶点填充；style 非空时复制其材质层/tint/receiveLight）。
    [[nodiscard]] static TerrainTileData MakeFlatTile(const CellCoord& cell, float fillHeight,
                                                      const TerrainTileData* style = nullptr);

    // 新建资产目录并写出 terrain.json + 全部平地 tile bin。已存在（terrain.json 存在）→ 失败；
    // 单轴超过 kTerrainMaxTilesPerAxis 或中途失败时回滚已写文件（不留半成品目录）。
    [[nodiscard]] static bool Create(const std::string& dir, const std::string& name,
                                     const CellCoord& tileMin, const CellCoord& tileMax,
                                     float fillHeight = 0.0f, std::string* error = nullptr,
                                     const TerrainTileData* style = nullptr);
    // R2.3 旧包迁移：用已解码的 tile 集合直接写出资产（terrain.json 范围由 tile 包围盒推导）。
    // 已有 terrain.json → 失败；tiles 为空 / 超上限 / 重复 cell → 失败；失败回滚已写文件。
    [[nodiscard]] static bool CreateWithTiles(const std::string& dir, const std::string& name,
                                              const std::vector<TerrainTileData>& tiles,
                                              std::string* error = nullptr);

    // ---- 加载 / 保存 ----
    [[nodiscard]] bool Load(const std::string& dir, std::string* error = nullptr);
    [[nodiscard]] bool IsLoaded() const noexcept { return m_Loaded; }
    [[nodiscard]] const TerrainAssetMeta& Meta() const noexcept { return m_Meta; }
    [[nodiscard]] const std::string& Dir() const noexcept { return m_Dir; }
    [[nodiscard]] bool IsInRange(const CellCoord& cell) const noexcept;
    [[nodiscard]] int TileCount() const noexcept;
    [[nodiscard]] std::vector<CellCoord> AllTiles() const;

    // 只重写脏 tile bin（meta 变化时同时写 terrain.json）；未脏文件不触碰。
    [[nodiscard]] bool SaveDirty(std::string* error = nullptr);
    // 强制写 terrain.json（SaveDirty 在 meta 脏时自动调用）。
    [[nodiscard]] bool SaveMeta(std::string* error = nullptr);
    [[nodiscard]] bool IsMetaDirty() const noexcept { return m_MetaDirty; }

    // ---- tile 访问 ----
    // 取 tile（懒读缓存；越界/不存在/解码失败返回 nullptr 并记 ERROR）。
    [[nodiscard]] const TerrainTileData* Tile(const CellCoord& cell);
    // 取可写 tile 并标脏（不存在返回 nullptr）。
    [[nodiscard]] TerrainTileData* Edit(const CellCoord& cell);
    // 替换 tile（data.cell 必须等于 cell 且在范围内）；标脏。
    bool SetTile(const CellCoord& cell, TerrainTileData data);
    // 安装后台 IO 已解码的 tile（不标脏；范围/坐标校验失败返回 false）。
    bool InstallLoadedTile(const CellCoord& cell, TerrainTileData data);
    // 从缓存移除（仅未脏可移除；返回是否移除）。
    bool DropCachedTile(const CellCoord& cell);

    [[nodiscard]] bool IsTileDirty(const CellCoord& cell) const;
    [[nodiscard]] std::vector<CellCoord> DirtyTiles() const;
    [[nodiscard]] std::size_t DirtyCount() const noexcept { return m_Dirty.size(); }
    void MarkTileDirty(const CellCoord& cell);
    [[nodiscard]] bool HasTileFile(const CellCoord& cell) const;

    // 扩范围（只扩不缩）：并集更新 meta；新覆盖且无文件/无缓存的 tile 生成平地并标脏。
    // 结果单轴超过 kTerrainMaxTilesPerAxis 时拒绝（返回 false，meta 不变）。
    bool EnsureRange(const CellCoord& min, const CellCoord& max, float fillHeight = 0.0f);

private:
    TerrainAssetMeta m_Meta{};
    std::string m_Dir;
    bool m_Loaded = false;
    bool m_MetaDirty = false;
    std::unordered_map<CellCoord, TerrainTileData, CellCoordHash> m_Tiles;
    std::unordered_set<CellCoord, CellCoordHash> m_Dirty;
    std::unordered_set<CellCoord, CellCoordHash> m_Missing;
};

} // namespace gs
