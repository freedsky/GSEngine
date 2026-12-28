#include "foundation/World/TerrainPatch.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "core/Log.h"
#include "foundation/TerrainFixture.h"
#include "foundation/World/WorldByteCodec.h"

namespace gs {
namespace {

using namespace world_codec;

constexpr usize kMaxTexturePathLength = 4096;

bool FailDecode(std::string* error, std::string message) {
    GS_LOG_ERROR("TERRAIN 段解码失败: {}", message);
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

struct QuadRange {
    int minCol = std::numeric_limits<int>::max();
    int maxCol = std::numeric_limits<int>::min();
    int minRow = std::numeric_limits<int>::max();
    int maxRow = std::numeric_limits<int>::min();
    int quadCount = 0;
};

} // namespace

bool TerrainPatch::HasValidShape() const noexcept {
    if (globalGridSize < 2 || cols < 2 || rows < 2) {
        return false;
    }
    if (static_cast<int>(startCol) + static_cast<int>(cols) > static_cast<int>(globalGridSize) ||
        static_cast<int>(startRow) + static_cast<int>(rows) > static_cast<int>(globalGridSize)) {
        return false;
    }
    if (!std::isfinite(extent) || extent <= 0.0f) {
        return false;
    }
    if (!std::isfinite(material.tint.r) || !std::isfinite(material.tint.g) ||
        !std::isfinite(material.tint.b) || !std::isfinite(material.tint.a)) {
        return false;
    }
    if (material.texturePath.size() > kMaxTexturePathLength) {
        return false;
    }
    const usize expected = static_cast<usize>(cols) * static_cast<usize>(rows);
    if (heights.size() != expected) {
        return false;
    }
    for (const float h : heights) {
        if (!std::isfinite(h)) {
            return false;
        }
    }
    return true;
}

std::vector<TerrainPatchCell> SplitTerrainFixtureIntoPatches(const TerrainPatchMaterial& material) {
    std::vector<TerrainPatchCell> out;
    const int gridSize = kTerrainGridSize;
    const int quadsPerSide = gridSize - 1;

    // 归属：quad 质心（double 精度）→ cell。质心 x/z 为解析有理数，跨格判定不受 float 舍入影响。
    const double extentD = static_cast<double>(kTerrainWorldExtent);
    const double halfD = extentD * 0.5;
    const double cellsD = static_cast<double>(quadsPerSide);
    const double cellD = static_cast<double>(kWorldCellSize);
    std::map<CellCoord, QuadRange> ranges;
    for (int row = 0; row < quadsPerSide; ++row) {
        const double cz = -halfD + ((static_cast<double>(row) + 0.5) / cellsD) * extentD;
        const int cellY = static_cast<int>(std::floor(cz / cellD));
        for (int col = 0; col < quadsPerSide; ++col) {
            const double cx = -halfD + ((static_cast<double>(col) + 0.5) / cellsD) * extentD;
            const int cellX = static_cast<int>(std::floor(cx / cellD));
            QuadRange& range = ranges[CellCoord{cellX, cellY}];
            range.minCol = std::min(range.minCol, col);
            range.maxCol = std::max(range.maxCol, col);
            range.minRow = std::min(range.minRow, row);
            range.maxRow = std::max(range.maxRow, row);
            ++range.quadCount;
        }
    }

    out.reserve(ranges.size());
    for (const auto& [coord, range] : ranges) {
        const int cols = range.maxCol - range.minCol + 2; // quad 包围盒 + 1 → 顶点范围
        const int rows = range.maxRow - range.minRow + 2;
        if (range.quadCount != (range.maxCol - range.minCol + 1) * (range.maxRow - range.minRow + 1)) {
            // 理论上不会发生（规则矩形网格按单调质心切 cell 必为连续矩形），防御性报错。
            GS_LOG_ERROR("地形 patch 切分: cell ({},{}) 归属 quad 非矩形（{} quads vs {}x{}）",
                         coord.x, coord.y, range.quadCount, range.maxCol - range.minCol + 1,
                         range.maxRow - range.minRow + 1);
            return {};
        }
        TerrainPatchCell cell;
        cell.coord = coord;
        cell.patch.globalGridSize = static_cast<u16>(gridSize);
        cell.patch.startCol = static_cast<u16>(range.minCol);
        cell.patch.startRow = static_cast<u16>(range.minRow);
        cell.patch.cols = static_cast<u16>(cols);
        cell.patch.rows = static_cast<u16>(rows);
        cell.patch.extent = kTerrainWorldExtent;
        cell.patch.material = material;
        cell.patch.heights.resize(static_cast<usize>(cols) * static_cast<usize>(rows));
        for (int row = 0; row < rows; ++row) {
            for (int col = 0; col < cols; ++col) {
                const glm::vec2 xz = TerrainGridXZ(range.minCol + col, range.minRow + row, gridSize,
                                                   kTerrainWorldExtent);
                cell.patch.heights[static_cast<usize>(row) * static_cast<usize>(cols) +
                                   static_cast<usize>(col)] = TerrainHeight(xz.x, xz.y);
            }
        }
        out.push_back(std::move(cell));
    }
    return out;
}

std::vector<u8> EncodeTerrainPatch(const TerrainPatch& patch) {
    if (!patch.HasValidShape()) {
        GS_LOG_ERROR("TERRAIN 段编码失败: patch 形状/数值非法（grid={} start=({},{}) {}x{} extent={} "
                     "heights={}）",
                     patch.globalGridSize, patch.startCol, patch.startRow, patch.cols, patch.rows,
                     patch.extent, patch.heights.size());
        return {};
    }
    std::vector<u8> out;
    out.reserve(TerrainPatch::kHeaderSize + patch.material.texturePath.size() +
                patch.heights.size() * sizeof(float));
    AppendU16(out, TerrainPatch::kVersion);
    AppendU16(out, 0); // flags
    AppendU16(out, patch.globalGridSize);
    AppendU16(out, patch.startCol);
    AppendU16(out, patch.startRow);
    AppendU16(out, patch.cols);
    AppendU16(out, patch.rows);
    AppendU16(out, 0); // reserved
    AppendF32(out, patch.extent);
    AppendF32(out, patch.material.tint.r);
    AppendF32(out, patch.material.tint.g);
    AppendF32(out, patch.material.tint.b);
    AppendF32(out, patch.material.tint.a);
    out.push_back(patch.material.receiveLight ? 1u : 0u);
    out.push_back(0); // pad[3]
    out.push_back(0);
    out.push_back(0);
    AppendU32(out, static_cast<u32>(patch.material.texturePath.size()));
    out.insert(out.end(), patch.material.texturePath.begin(), patch.material.texturePath.end());
    for (const float h : patch.heights) {
        AppendF32(out, h);
    }
    return out;
}

bool DecodeTerrainPatch(const u8* data, usize size, TerrainPatch& out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (data == nullptr || size < TerrainPatch::kHeaderSize) {
        return FailDecode(error, "数据过短（不足 " + std::to_string(TerrainPatch::kHeaderSize) +
                                     " 字节头）");
    }
    const u16 version = ReadU16(data + 0);
    const u16 flags = ReadU16(data + 2);
    const u16 globalGridSize = ReadU16(data + 4);
    const u16 startCol = ReadU16(data + 6);
    const u16 startRow = ReadU16(data + 8);
    const u16 cols = ReadU16(data + 10);
    const u16 rows = ReadU16(data + 12);
    const u16 reserved = ReadU16(data + 14);
    if (version != TerrainPatch::kVersion) {
        return FailDecode(error, "不认识的版本 " + std::to_string(version));
    }
    if (flags != 0 || reserved != 0) {
        return FailDecode(error, "flags/reserved 非 0（预留字段必须为 0）");
    }
    if (globalGridSize < 2 || cols < 2 || rows < 2) {
        return FailDecode(error, "网格尺寸非法（global=" + std::to_string(globalGridSize) +
                                     " cols=" + std::to_string(cols) + " rows=" +
                                     std::to_string(rows) + "）");
    }
    if (static_cast<int>(startCol) + static_cast<int>(cols) > static_cast<int>(globalGridSize) ||
        static_cast<int>(startRow) + static_cast<int>(rows) > static_cast<int>(globalGridSize)) {
        return FailDecode(error, "起始行列越界（start=(" + std::to_string(startCol) + "," +
                                     std::to_string(startRow) + ") size=" + std::to_string(cols) +
                                     "x" + std::to_string(rows) + "）");
    }
    const float extent = ReadF32(data + 16);
    if (!std::isfinite(extent) || extent <= 0.0f) {
        return FailDecode(error, "extent 非有限或非正");
    }
    glm::vec4 tint{ReadF32(data + 20), ReadF32(data + 24), ReadF32(data + 28), ReadF32(data + 32)};
    if (!std::isfinite(tint.r) || !std::isfinite(tint.g) || !std::isfinite(tint.b) ||
        !std::isfinite(tint.a)) {
        return FailDecode(error, "tint 含非有限值");
    }
    const u8 receiveLight = data[36];
    if (receiveLight > 1) {
        return FailDecode(error, "receiveLight 非 0/1");
    }
    const u32 textureLength = ReadU32(data + 40);
    if (textureLength > kMaxTexturePathLength) {
        return FailDecode(error, "texturePath 过长: " + std::to_string(textureLength));
    }
    usize offset = TerrainPatch::kHeaderSize;
    if (static_cast<usize>(textureLength) > size - offset) {
        return FailDecode(error, "texturePath 越界（长度 " + std::to_string(textureLength) + "）");
    }
    std::string texturePath(reinterpret_cast<const char*>(data + offset),
                            static_cast<std::size_t>(textureLength));
    offset += static_cast<usize>(textureLength);

    const usize heightCount = static_cast<usize>(cols) * static_cast<usize>(rows);
    const usize heightBytes = heightCount * sizeof(float);
    if (size - offset != heightBytes) {
        return FailDecode(error, "高度数据长度不符（期望 " + std::to_string(heightBytes) +
                                     " 字节，实际 " + std::to_string(size - offset) + "）");
    }
    TerrainPatch patch;
    patch.globalGridSize = globalGridSize;
    patch.startCol = startCol;
    patch.startRow = startRow;
    patch.cols = cols;
    patch.rows = rows;
    patch.extent = extent;
    patch.material.texturePath = std::move(texturePath);
    patch.material.tint = tint;
    patch.material.receiveLight = receiveLight != 0;
    patch.heights.resize(heightCount);
    for (usize i = 0; i < heightCount; ++i) {
        const float h = ReadF32(data + offset + i * sizeof(float));
        if (!std::isfinite(h)) {
            return FailDecode(error, "高度含非有限值（索引 " + std::to_string(i) + "）");
        }
        patch.heights[i] = h;
    }
    out = std::move(patch);
    return true;
}

bool DecodeTerrainPatch(const std::vector<u8>& bytes, TerrainPatch& out, std::string* error) {
    return DecodeTerrainPatch(bytes.data(), bytes.size(), out, error);
}

MeshData MakeTerrainPatchMeshData(const TerrainPatch& patch) {
    MeshData data;
    if (!patch.HasValidShape()) {
        return data;
    }
    const int cols = static_cast<int>(patch.cols);
    const int rows = static_cast<int>(patch.rows);
    const int gridSize = static_cast<int>(patch.globalGridSize);
    const int cellsPerSide = gridSize - 1;
    data.vertices.resize(static_cast<usize>(cols) * static_cast<usize>(rows));
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            const int globalCol = static_cast<int>(patch.startCol) + col;
            const int globalRow = static_cast<int>(patch.startRow) + row;
            const glm::vec2 xz = TerrainGridXZ(globalCol, globalRow, gridSize, patch.extent);
            MeshVertex& vertex =
                data.vertices[static_cast<usize>(row) * static_cast<usize>(cols) +
                              static_cast<usize>(col)];
            vertex.position = glm::vec3{
                xz.x, patch.heights[static_cast<usize>(row) * static_cast<usize>(cols) +
                                    static_cast<usize>(col)],
                xz.y};
            vertex.normal = TerrainNormal(xz.x, xz.y);
            vertex.uv = glm::vec2{static_cast<float>(globalCol) /
                                      static_cast<float>(cellsPerSide),
                                  static_cast<float>(globalRow) /
                                      static_cast<float>(cellsPerSide)};
        }
    }
    const int quadsX = cols - 1;
    const int quadsZ = rows - 1;
    data.indices.reserve(static_cast<usize>(quadsX) * static_cast<usize>(quadsZ) * 6u);
    for (int row = 0; row < quadsZ; ++row) {
        for (int col = 0; col < quadsX; ++col) {
            const u32 topLeft = static_cast<u32>(row * cols + col);
            const u32 topRight = topLeft + 1u;
            const u32 bottomLeft = static_cast<u32>((row + 1) * cols + col);
            const u32 bottomRight = bottomLeft + 1u;
            // 与 MakeTerrainMeshData 相同的逆时针绕序与拆分（上左→下左→上右 / 上右→下左→下右）。
            data.indices.push_back(topLeft);
            data.indices.push_back(bottomLeft);
            data.indices.push_back(topRight);
            data.indices.push_back(topRight);
            data.indices.push_back(bottomLeft);
            data.indices.push_back(bottomRight);
        }
    }
    return data;
}

} // namespace gs
