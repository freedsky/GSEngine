#include "foundation/Terrain/TerrainCodec.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "core/Log.h"
#include "foundation/World/TerrainPatch.h"
#include "foundation/World/WorldByteCodec.h"

namespace gs {
namespace {

using namespace world_codec;

bool FailDecode(std::string* error, std::string message) {
    GS_LOG_ERROR("TERRAIN 段解码失败: {}", message);
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

bool IsValidCellCoord(const CellCoord& cell) noexcept {
    return cell.x >= -kWorldCellCoordLimit && cell.x <= kWorldCellCoordLimit &&
           cell.y >= -kWorldCellCoordLimit && cell.y <= kWorldCellCoordLimit;
}

bool DecodeTerrainTileV2(const u8* data, usize size, TerrainTileData& out, std::string* error) {
    if (data == nullptr || size < kTerrainTileHeaderSize) {
        return FailDecode(error, "v2 数据过短（不足 " + std::to_string(kTerrainTileHeaderSize) +
                                     " 字节头）");
    }
    const u16 version = ReadU16(data + 0);
    const u16 flags = ReadU16(data + 2);
    const u16 grid = ReadU16(data + 4);
    const u8 layerCount = data[6];
    const u8 receiveLight = data[7];
    const i32 cellX = ReadI32(data + 8);
    const i32 cellY = ReadI32(data + 12);
    const float cellSize = ReadF32(data + 16);
    const glm::vec4 tint{ReadF32(data + 20), ReadF32(data + 24), ReadF32(data + 28),
                         ReadF32(data + 32)};
    if (version != kTerrainTileVersion) {
        return FailDecode(error, "v2 版本字段异常: " + std::to_string(version));
    }
    if (flags != 0) {
        return FailDecode(error, "flags 非 0（预留字段必须为 0）");
    }
    if (grid != static_cast<u16>(kTerrainTileGrid)) {
        return FailDecode(error, "grid 非 " + std::to_string(kTerrainTileGrid) + "（实际 " +
                                     std::to_string(grid) + "）");
    }
    if (layerCount > 4) {
        return FailDecode(error, "layerCount 超出 0..4（实际 " + std::to_string(layerCount) + "）");
    }
    if (receiveLight > 1) {
        return FailDecode(error, "receiveLight 非 0/1");
    }
    const CellCoord cell{static_cast<int>(cellX), static_cast<int>(cellY)};
    if (!IsValidCellCoord(cell)) {
        return FailDecode(error, "cell 坐标越界（±" + std::to_string(kWorldCellCoordLimit) + "）");
    }
    if (!std::isfinite(cellSize) || cellSize != kWorldCellSize) {
        return FailDecode(error, "cellSize 非 " + std::to_string(kWorldCellSize) + " 或非有限");
    }
    if (!std::isfinite(tint.r) || !std::isfinite(tint.g) || !std::isfinite(tint.b) ||
        !std::isfinite(tint.a)) {
        return FailDecode(error, "tint 含非有限值");
    }

    u32 textureLengths[4]{};
    float uvScales[4]{};
    usize pathBytes = 0;
    for (int i = 0; i < 4; ++i) {
        const u8* descriptor = data + 36 + static_cast<usize>(i) * 8u;
        textureLengths[i] = ReadU32(descriptor);
        uvScales[i] = ReadF32(descriptor + 4);
        if (i < static_cast<int>(layerCount)) {
            if (textureLengths[i] > kTerrainTileMaxTexturePath) {
                return FailDecode(error, "layer " + std::to_string(i) +
                                             " texturePath 过长: " +
                                             std::to_string(textureLengths[i]));
            }
            if (!std::isfinite(uvScales[i]) || !(uvScales[i] > 0.0f)) {
                return FailDecode(error, "layer " + std::to_string(i) +
                                             " uvScale 非有限或非正");
            }
            pathBytes += static_cast<usize>(textureLengths[i]);
        } else {
            if (textureLengths[i] != 0) {
                return FailDecode(error, "未用 layer " + std::to_string(i) +
                                             " textureLen 必须为 0（实际 " +
                                             std::to_string(textureLengths[i]) + "）");
            }
            if (uvScales[i] != 0.0f) {
                return FailDecode(error, "未用 layer " + std::to_string(i) +
                                             " uvScale 必须为 0");
            }
        }
    }

    usize offset = kTerrainTileHeaderSize;
    if (pathBytes > size - offset) {
        return FailDecode(error, "纹理路径越界（总长度 " + std::to_string(pathBytes) + "）");
    }
    TerrainTileData tile;
    tile.cell = cell;
    tile.layerCount = layerCount;
    tile.receiveLight = receiveLight != 0;
    tile.tint = tint;
    for (int i = 0; i < 4; ++i) {
        if (i < static_cast<int>(layerCount)) {
            const usize length = static_cast<usize>(textureLengths[i]);
            tile.layers[i].texturePath.assign(reinterpret_cast<const char*>(data + offset), length);
            tile.layers[i].uvScale = uvScales[i];
            offset += length;
        } else {
            tile.layers[i].texturePath.clear();
            tile.layers[i].uvScale = 0.0f;
        }
    }
    const usize bodyBytes = kTerrainTileHeightBytes + kTerrainTileWeightBytes;
    if (size - offset != bodyBytes) {
        return FailDecode(error, "体长度不符（路径后期望 " + std::to_string(bodyBytes) +
                                     " 字节，实际 " + std::to_string(size - offset) + "）");
    }

    for (usize i = 0; i < kTerrainTileHeightCount; ++i) {
        const float h = ReadF32(data + offset + i * sizeof(float));
        if (!std::isfinite(h)) {
            return FailDecode(error, "高度含非有限值（索引 " + std::to_string(i) + "）");
        }
        tile.heights[i] = h;
    }
    offset += kTerrainTileHeightBytes;

    for (usize v = 0; v < kTerrainTileVertices; ++v) {
        u32 sum = 0;
        for (int layer = 0; layer < 4; ++layer) {
            const u8 w = data[offset + v * 4u + static_cast<usize>(layer)];
            if (layer >= static_cast<int>(layerCount) && w != 0) {
                return FailDecode(error, "顶点 " + std::to_string(v) + " 未用层 " +
                                             std::to_string(layer) + " 权重非 0");
            }
            sum += w;
            tile.weights[v * 4u + static_cast<usize>(layer)] = w;
        }
        if (sum > 255u) {
            return FailDecode(error, "顶点 " + std::to_string(v) + " 权重和超过 255（" +
                                         std::to_string(sum) + "）");
        }
    }

    out = std::move(tile);
    return true;
}

// v1 → v2 只读兼容迁移：cell 由 patch 世界包围盒中心推出；高度按 patch 网格范围
// 双线性重采样到 17×17。v1 的 511 细分网格与 1 m tile 网格边界不完全重合，按 patch
// 自身范围拉伸可保证相邻 tile 共享边界取到同一个 patch 顶点（逐位相等、无裂缝）。
bool MigrateTerrainPatchV1(const TerrainPatch& patch, TerrainTileData& out) {
    const double gridDiv = static_cast<double>(patch.globalGridSize - 1);
    const double extent = static_cast<double>(patch.extent);
    const double x0 = -extent * 0.5 +
                      (static_cast<double>(patch.startCol) / gridDiv) * extent;
    const double x1 = -extent * 0.5 +
                      (static_cast<double>(patch.startCol + patch.cols - 1) / gridDiv) * extent;
    const double z0 = -extent * 0.5 +
                      (static_cast<double>(patch.startRow) / gridDiv) * extent;
    const double z1 = -extent * 0.5 +
                      (static_cast<double>(patch.startRow + patch.rows - 1) / gridDiv) * extent;
    const CellCoord cell = WorldToCell(static_cast<float>((x0 + x1) * 0.5),
                                       static_cast<float>((z0 + z1) * 0.5));
    if (!IsValidCellCoord(cell)) {
        return false;
    }

    const int cols = static_cast<int>(patch.cols);
    const int rows = static_cast<int>(patch.rows);
    auto hAt = [&patch, cols, rows](int col, int row) noexcept -> float {
        const int c = std::clamp(col, 0, cols - 1);
        const int r = std::clamp(row, 0, rows - 1);
        return patch.heights[static_cast<usize>(r) * static_cast<usize>(cols) +
                             static_cast<usize>(c)];
    };

    TerrainTileData tile;
    tile.cell = cell;
    tile.layerCount = 1;
    tile.layers[0].texturePath = patch.material.texturePath;
    tile.layers[0].uvScale = 8.0f;
    for (int i = 1; i < 4; ++i) {
        tile.layers[i].texturePath.clear();
        tile.layers[i].uvScale = 0.0f;
    }
    tile.tint = patch.material.tint;
    tile.receiveLight = patch.material.receiveLight;

    for (int row = 0; row < kTerrainTileGrid; ++row) {
        const float u = static_cast<float>(row) / static_cast<float>(kTerrainCellQuads);
        const float fy = u * static_cast<float>(rows - 1);
        int r0 = static_cast<int>(std::floor(fy));
        r0 = std::clamp(r0, 0, rows - 2);
        const float tz = std::clamp(fy - static_cast<float>(r0), 0.0f, 1.0f);
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const float v = static_cast<float>(col) / static_cast<float>(kTerrainCellQuads);
            const float fx = v * static_cast<float>(cols - 1);
            int c0 = static_cast<int>(std::floor(fx));
            c0 = std::clamp(c0, 0, cols - 2);
            const float tx = std::clamp(fx - static_cast<float>(c0), 0.0f, 1.0f);
            const float h00 = hAt(c0, r0);
            const float h10 = hAt(c0 + 1, r0);
            const float h01 = hAt(c0, r0 + 1);
            const float h11 = hAt(c0 + 1, r0 + 1);
            const usize index =
                static_cast<usize>(row) * static_cast<usize>(kTerrainTileGrid) +
                static_cast<usize>(col);
            tile.heights[index] = h00 * (1.0f - tx) * (1.0f - tz) +
                                  h10 * tx * (1.0f - tz) + h01 * (1.0f - tx) * tz +
                                  h11 * tx * tz;
            tile.weights[index * 4u] = 255;
        }
    }
    out = std::move(tile);
    return true;
}

} // namespace

std::vector<u8> EncodeTerrainTile(const TerrainTileData& tile) {
    auto fail = [](const std::string& message) -> std::vector<u8> {
        GS_LOG_ERROR("TERRAIN 段编码失败: {}", message);
        return {};
    };
    if (tile.layerCount > 4) {
        return fail("layerCount 超出 0..4（" + std::to_string(tile.layerCount) + "）");
    }
    if (!IsValidCellCoord(tile.cell)) {
        return fail("cell 坐标越界（±" + std::to_string(kWorldCellCoordLimit) + "）");
    }
    if (!std::isfinite(tile.tint.r) || !std::isfinite(tile.tint.g) ||
        !std::isfinite(tile.tint.b) || !std::isfinite(tile.tint.a)) {
        return fail("tint 含非有限值");
    }
    for (int i = 0; i < static_cast<int>(tile.layerCount); ++i) {
        if (tile.layers[i].texturePath.size() > kTerrainTileMaxTexturePath) {
            return fail("layer " + std::to_string(i) + " texturePath 超过 4096 字节");
        }
        if (!std::isfinite(tile.layers[i].uvScale) || !(tile.layers[i].uvScale > 0.0f)) {
            return fail("layer " + std::to_string(i) + " uvScale 非有限或非正");
        }
    }
    for (usize i = 0; i < kTerrainTileHeightCount; ++i) {
        if (!std::isfinite(tile.heights[i])) {
            return fail("高度含非有限值（索引 " + std::to_string(i) + "）");
        }
    }
    for (usize v = 0; v < kTerrainTileVertices; ++v) {
        u32 sum = 0;
        for (int layer = 0; layer < 4; ++layer) {
            const u8 w = tile.weights[v * 4u + static_cast<usize>(layer)];
            if (layer >= static_cast<int>(tile.layerCount) && w != 0) {
                return fail("顶点 " + std::to_string(v) + " 未用层 " + std::to_string(layer) +
                            " 权重非 0");
            }
            sum += w;
        }
        if (sum > 255u) {
            return fail("顶点 " + std::to_string(v) + " 权重和超过 255（" + std::to_string(sum) +
                        "）");
        }
    }

    std::vector<u8> out;
    out.reserve(kTerrainTileHeaderSize + kTerrainTileHeightBytes + kTerrainTileWeightBytes +
                tile.layers[0].texturePath.size() + tile.layers[1].texturePath.size() +
                tile.layers[2].texturePath.size() + tile.layers[3].texturePath.size());
    AppendU16(out, kTerrainTileVersion);
    AppendU16(out, 0); // flags
    AppendU16(out, static_cast<u16>(kTerrainTileGrid));
    out.push_back(tile.layerCount);
    out.push_back(tile.receiveLight ? 1u : 0u);
    AppendI32(out, static_cast<i32>(tile.cell.x));
    AppendI32(out, static_cast<i32>(tile.cell.y));
    AppendF32(out, kWorldCellSize);
    AppendF32(out, tile.tint.r);
    AppendF32(out, tile.tint.g);
    AppendF32(out, tile.tint.b);
    AppendF32(out, tile.tint.a);
    for (int i = 0; i < 4; ++i) {
        if (i < static_cast<int>(tile.layerCount)) {
            AppendU32(out, static_cast<u32>(tile.layers[i].texturePath.size()));
            AppendF32(out, tile.layers[i].uvScale);
        } else {
            AppendU32(out, 0);
            AppendF32(out, 0.0f);
        }
    }
    for (int i = 0; i < static_cast<int>(tile.layerCount); ++i) {
        const std::string& path = tile.layers[i].texturePath;
        out.insert(out.end(), path.begin(), path.end());
    }
    for (const float h : tile.heights) {
        AppendF32(out, h);
    }
    out.insert(out.end(), tile.weights.begin(), tile.weights.end());
    return out;
}

bool DecodeTerrainTile(const u8* data, usize size, TerrainTileData& out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (data == nullptr || size < 2) {
        return FailDecode(error, "数据过短（不足 2 字节版本字段）");
    }
    const u16 version = ReadU16(data);
    if (version == kTerrainTileVersion) {
        return DecodeTerrainTileV2(data, size, out, error);
    }
    if (version == kTerrainV1Version) {
        TerrainPatch patch;
        if (!DecodeTerrainPatch(data, size, patch, error)) {
            return false;
        }
        if (!MigrateTerrainPatchV1(patch, out)) {
            return FailDecode(error, "v1 patch 迁移失败（cell 越界）");
        }
        return true;
    }
    return FailDecode(error, "不认识的版本 " + std::to_string(version) +
                                 "（仅支持 v1 兼容只读与 v2）");
}

bool DecodeTerrainTile(const std::vector<u8>& bytes, TerrainTileData& out, std::string* error) {
    return DecodeTerrainTile(bytes.data(), bytes.size(), out, error);
}

} // namespace gs
