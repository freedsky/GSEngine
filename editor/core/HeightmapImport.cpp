#include "editor/core/HeightmapImport.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "assets/AssetPaths.h"
#include "assets/loaders/StbImageLoader.h"
#include "core/Log.h"
#include "foundation/Terrain/TerrainCodec.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/WorldIndex.h"
#include "foundation/World/WorldLayout.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

bool IsAbsolutePath(const std::string& path) {
    if (path.size() >= 2 && path[1] == ':') {
        return true;
    }
    return !path.empty() && (path.front() == '/' || path.front() == '\\');
}

bool IsValidWorldName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    if (name.front() == ' ' || name.back() == ' ') {
        return false;
    }
    for (const unsigned char c : name) {
        if (c < 0x20 || c == 0x7F) {
            return false;
        }
        switch (c) {
        case '/':
        case '\\':
        case ':':
        case '*':
        case '?':
        case '"':
        case '<':
        case '>':
        case '|':
            return false;
        default:
            break;
        }
    }
    return true;
}

std::string ResolveHeightmapPath(const std::string& path) {
    if (path.empty() || IsAbsolutePath(path) || FileSystem::Exists(path)) {
        return path;
    }
    const std::string underAssets = AssetPaths::PathOf(path);
    if (!underAssets.empty() && FileSystem::Exists(underAssets)) {
        return underAssets;
    }
    return path;
}

double SampleBilinear(const Image16Gray& image, double sx, double sy) {
    const int w = image.width;
    const int h = image.height;
    sx = std::clamp(sx, 0.0, static_cast<double>(w - 1));
    sy = std::clamp(sy, 0.0, static_cast<double>(h - 1));
    const int x0 = static_cast<int>(std::floor(sx));
    const int y0 = static_cast<int>(std::floor(sy));
    const int x1 = std::min(x0 + 1, w - 1);
    const int y1 = std::min(y0 + 1, h - 1);
    const double tx = sx - static_cast<double>(x0);
    const double ty = sy - static_cast<double>(y0);
    const double v00 = static_cast<double>(image.PixelAt(x0, y0));
    const double v10 = static_cast<double>(image.PixelAt(x1, y0));
    const double v01 = static_cast<double>(image.PixelAt(x0, y1));
    const double v11 = static_cast<double>(image.PixelAt(x1, y1));
    return (v00 * (1.0 - tx) + v10 * tx) * (1.0 - ty) +
           (v01 * (1.0 - tx) + v11 * tx) * ty;
}

} // namespace

bool BuildTerrainTilesFromHeightmap16(const Image16Gray& image,
                                      const HeightmapImportOptions& options,
                                      std::vector<TerrainTileData>& outTiles,
                                      HeightmapImportStats* stats, std::string* error) {
    outTiles.clear();
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("高度图导入失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    if (image.Empty()) {
        return fail("高度图数据为空");
    }
    if (!std::isfinite(options.heightScale) || !std::isfinite(options.baseHeight)) {
        return fail("高度缩放/基准高度非有限值");
    }

    const int tilesX = (image.width + kTerrainCellQuads - 1) / kTerrainCellQuads;
    const int tilesY = (image.height + kTerrainCellQuads - 1) / kTerrainCellQuads;
    if (tilesX <= 0 || tilesY <= 0) {
        return fail("高度图尺寸非法");
    }
    const int sampleGridX = tilesX * kTerrainCellQuads + 1;
    const int sampleGridY = tilesY * kTerrainCellQuads + 1;

    // 双线性重采样到采样网格（端点对齐：输出首末采样对应输入首末像素）。
    std::vector<float> samples(static_cast<std::size_t>(sampleGridX) *
                               static_cast<std::size_t>(sampleGridY));
    float minHeight = std::numeric_limits<float>::infinity();
    float maxHeight = -std::numeric_limits<float>::infinity();
    for (int sy = 0; sy < sampleGridY; ++sy) {
        const double srcY = sampleGridY > 1
                                ? static_cast<double>(sy) *
                                      static_cast<double>(image.height - 1) /
                                      static_cast<double>(sampleGridY - 1)
                                : 0.0;
        for (int sx = 0; sx < sampleGridX; ++sx) {
            const double srcX = sampleGridX > 1
                                    ? static_cast<double>(sx) *
                                          static_cast<double>(image.width - 1) /
                                          static_cast<double>(sampleGridX - 1)
                                    : 0.0;
            const double value = SampleBilinear(image, srcX, srcY);
            const float height = static_cast<float>(
                value / 65535.0 * static_cast<double>(options.heightScale) +
                static_cast<double>(options.baseHeight));
            samples[static_cast<std::size_t>(sy) * static_cast<std::size_t>(sampleGridX) +
                    static_cast<std::size_t>(sx)] = height;
            minHeight = std::min(minHeight, height);
            maxHeight = std::max(maxHeight, height);
        }
    }

    int layerCount = 1;
    for (int i = 0; i < 4; ++i) {
        if (!options.layerTexturePaths[static_cast<std::size_t>(i)].empty()) {
            layerCount = std::max(layerCount, i + 1);
        }
    }
    int originCellX = options.originCellX;
    int originCellY = options.originCellY;
    if (options.centerOrigin) {
        originCellX = -(tilesX / 2);
        originCellY = -(tilesY / 2);
    }

    outTiles.reserve(static_cast<std::size_t>(tilesX) * static_cast<std::size_t>(tilesY));
    for (int ty = 0; ty < tilesY; ++ty) {
        for (int tx = 0; tx < tilesX; ++tx) {
            TerrainTileData tile;
            tile.cell = CellCoord{originCellX + tx, originCellY + ty};
            tile.layerCount = static_cast<u8>(layerCount);
            for (int i = 0; i < 4; ++i) {
                if (i < layerCount) {
                    tile.layers[static_cast<std::size_t>(i)].texturePath =
                        options.layerTexturePaths[static_cast<std::size_t>(i)];
                    const float scale = options.layerUvScales[static_cast<std::size_t>(i)];
                    tile.layers[static_cast<std::size_t>(i)].uvScale =
                        (std::isfinite(scale) && scale > 0.0f) ? scale : 8.0f;
                } else {
                    tile.layers[static_cast<std::size_t>(i)].texturePath.clear();
                    tile.layers[static_cast<std::size_t>(i)].uvScale = 0.0f;
                }
            }
            tile.tint = options.tint;
            tile.receiveLight = options.receiveLight;
            for (int row = 0; row < kTerrainTileGrid; ++row) {
                const int sampleRow = ty * kTerrainCellQuads + row;
                for (int col = 0; col < kTerrainTileGrid; ++col) {
                    const int sampleCol = tx * kTerrainCellQuads + col;
                    const std::size_t index =
                        static_cast<std::size_t>(row) * static_cast<std::size_t>(kTerrainTileGrid) +
                        static_cast<std::size_t>(col);
                    tile.heights[index] =
                        samples[static_cast<std::size_t>(sampleRow) *
                                    static_cast<std::size_t>(sampleGridX) +
                                static_cast<std::size_t>(sampleCol)];
                    tile.weights[index * 4u] = 255;
                }
            }
            outTiles.push_back(std::move(tile));
        }
    }

    if (stats != nullptr) {
        HeightmapImportStats result;
        result.sourceWidth = image.width;
        result.sourceHeight = image.height;
        result.sampleGridX = sampleGridX;
        result.sampleGridY = sampleGridY;
        result.tilesX = tilesX;
        result.tilesY = tilesY;
        result.minHeight = minHeight;
        result.maxHeight = maxHeight;
        result.cells = tilesX * tilesY;
        *stats = result;
    }
    return true;
}

bool GenerateWorldFromHeightmap(const std::string& heightmapPath, const std::string& worldName,
                                const std::string& outDir, const HeightmapImportOptions& options,
                                HeightmapImportStats* stats, std::string* error) {
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("高度图世界生成失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    if (heightmapPath.empty()) {
        return fail("高度图路径为空");
    }
    if (outDir.empty()) {
        return fail("输出目录为空");
    }
    const std::string resolvedName = worldName.empty() ? std::string{"heightmap_world"} : worldName;
    if (!IsValidWorldName(resolvedName)) {
        return fail("世界名非法（不能为空/含路径分隔符或 Windows 保留字符）: " + worldName);
    }
    const std::string resolvedHeightmap = ResolveHeightmapPath(heightmapPath);
    const auto image = LoadImage16Gray(resolvedHeightmap);
    if (!image) {
        return fail("无法读取 16bit 高度图: " + heightmapPath);
    }
    std::vector<TerrainTileData> tiles;
    HeightmapImportStats localStats;
    std::string buildError;
    if (!BuildTerrainTilesFromHeightmap16(*image, options, tiles, &localStats, &buildError)) {
        return fail(buildError.empty() ? std::string{"高度图 tile 生成失败"} : buildError);
    }
    if (tiles.empty()) {
        return fail("高度图生成的 tile 为空");
    }

    const std::string indexPath = outDir + "/" + resolvedName + ".world";
    if (FileSystem::Exists(indexPath)) {
        return fail("目标世界已存在（避免覆盖既有资产）: " + indexPath);
    }
    const std::string cellsDir = outDir + "/cells";

    int originX = 0;
    int originY = 0;
    int minX = tiles.front().cell.x;
    int maxX = minX;
    int minY = tiles.front().cell.y;
    int maxY = minY;
    for (const TerrainTileData& tile : tiles) {
        minX = std::min(minX, tile.cell.x);
        maxX = std::max(maxX, tile.cell.x);
        minY = std::min(minY, tile.cell.y);
        maxY = std::max(maxY, tile.cell.y);
    }
    originX = minX;
    originY = minY;
    const int tilesX = localStats.tilesX;
    const int tilesY = localStats.tilesY;

    // 目标 cell 包与既有世界共享 cells/ 目录：任何目标包已存在都拒绝写入，避免覆盖。
    for (int y = 0; y <= maxY - minY; ++y) {
        for (int x = 0; x <= maxX - minX; ++x) {
            const CellCoord coord{originX + x, originY + y};
            const std::string target = outDir + "/" + WorldIndex::DefaultPackagePath(coord);
            if (FileSystem::Exists(target)) {
                return fail("目标 cell 包已存在（避免覆盖其他世界）: " + target);
            }
        }
    }
    if (!FileSystem::CreateDirectories(cellsDir)) {
        return fail("无法创建输出目录: " + cellsDir);
    }

    WorldIndex index;
    index.name = resolvedName;
    unsigned long long packageBytes = 0;
    std::vector<std::string> writtenPackages;
    writtenPackages.reserve(static_cast<std::size_t>(tilesX) * static_cast<std::size_t>(tilesY));
    const auto rollback = [&writtenPackages]() {
        for (const std::string& path : writtenPackages) {
            (void)FileSystem::RemoveFile(path);
        }
    };
    for (int y = 0; y <= maxY - minY; ++y) {
        for (int x = 0; x <= maxX - minX; ++x) {
            const CellCoord coord{originX + x, originY + y};
            const TerrainTileData& tile =
                tiles[static_cast<std::size_t>(y) * static_cast<std::size_t>(tilesX) +
                      static_cast<std::size_t>(x)];
            std::vector<u8> terrainBytes = EncodeTerrainTile(tile);
            if (terrainBytes.empty()) {
                rollback();
                return fail("TERRAIN 段编码失败: cell (" + std::to_string(coord.x) + "," +
                            std::to_string(coord.y) + ")");
            }
            CellPackage package;
            package.coord = coord;
            package.boundsMin = CellMinXZ(coord);
            package.boundsMax = CellMaxXZ(coord);
            package.SetSegment(CellSegmentType::Terrain, std::move(terrainBytes));
            const std::vector<u8> encoded = package.Encode();
            if (encoded.empty()) {
                rollback();
                return fail("GSCP 包编码失败: cell (" + std::to_string(coord.x) + "," +
                            std::to_string(coord.y) + ")");
            }
            const std::string relative = WorldIndex::DefaultPackagePath(coord);
            const std::string target = outDir + "/" + relative;
            if (!FileSystem::WriteText(
                    target,
                    std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size()))) {
                rollback();
                return fail("写入 cell 包失败: " + target);
            }
            writtenPackages.push_back(target);
            index.cells.push_back(MakeWorldCellEntry(coord, relative));
            packageBytes += encoded.size();
        }
    }
    if (!index.Save(indexPath)) {
        rollback();
        return fail("写入世界清单失败: " + indexPath);
    }
    localStats.packageBytes = packageBytes;
    if (stats != nullptr) {
        *stats = localStats;
    }
    GS_LOG_INFO(
        "高度图导入完成: {} → {} | {}x{} 重采样 → {}x{} tile（{} cell，高度 {:.2f}..{:.2f} m，包体 {} 字节）",
        heightmapPath, indexPath, localStats.sampleGridX, localStats.sampleGridY,
        tilesX, tilesY, localStats.cells, localStats.minHeight, localStats.maxHeight,
        packageBytes);
    return true;
}

} // namespace gs::editor
