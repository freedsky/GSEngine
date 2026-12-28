#pragma once

// ---- HeightmapImport（M17.4 16bit 高度图导入 → 地形 tile/世界）-------------------
// 输入 16bit 灰度 PNG：按 1 m 顶点间距生成 17×17 tile 网格（1 tile = 1 cell = 16 m）。
// 采样口径：输入 W×H 双线性重采样到采样网格 ((ceil(W/16)*16+1) × (ceil(H/16)*16+1))；
// 256×256 输入 → 257×257 采样点 → 16×16 tile 世界，相邻 tile 的共享边界顶点来自同一
// 采样数组，逐位相等（无几何接缝）。

#include <array>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "assets/Image.h"
#include "foundation/Terrain/TerrainTile.h"

namespace gs::editor {

struct HeightmapImportOptions {
    float heightScale = 16.0f; // 高度 = value/65535 * heightScale + baseHeight（米）
    float baseHeight = 0.0f;
    glm::vec4 tint{0.42f, 0.5f, 0.33f, 1.0f};
    bool receiveLight = true;
    std::array<std::string, 4> layerTexturePaths{};
    std::array<float, 4> layerUvScales{8.0f, 8.0f, 8.0f, 8.0f};
    int originCellX = 0;
    int originCellY = 0;
    bool centerOrigin = true; // true 时 16×16 tile 以原点为中心（x/y ∈ [-8,7]）
};

struct HeightmapImportStats {
    int sourceWidth = 0;
    int sourceHeight = 0;
    int sampleGridX = 0;
    int sampleGridY = 0;
    int tilesX = 0;
    int tilesY = 0;
    float minHeight = 0.0f;
    float maxHeight = 0.0f;
    int cells = 0;
    unsigned long long packageBytes = 0;
};

// 16bit 灰度图 → 地形 tile 列表（按 cell y 外循环、x 内循环；失败清空 outTiles）。
[[nodiscard]] bool BuildTerrainTilesFromHeightmap16(const Image16Gray& image,
                                                    const HeightmapImportOptions& options,
                                                    std::vector<TerrainTileData>& outTiles,
                                                    HeightmapImportStats* stats = nullptr,
                                                    std::string* error = nullptr);

// 读取高度图 PNG 并写出完整世界目录（.world 清单 + cells/*.gsc 的 TERRAIN 段）。
// heightmapPath 可为相对资源根路径（如 textures/terrain/heightmap_256.png）或绝对路径。
[[nodiscard]] bool GenerateWorldFromHeightmap(const std::string& heightmapPath,
                                              const std::string& worldName,
                                              const std::string& outDir,
                                              const HeightmapImportOptions& options,
                                              HeightmapImportStats* stats = nullptr,
                                              std::string* error = nullptr);

} // namespace gs::editor
