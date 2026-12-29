#include "foundation/Terrain/TerrainTile.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace gs {
namespace {

bool SameFloat(float a, float b) noexcept {
    return std::bit_cast<u32>(a) == std::bit_cast<u32>(b);
}

glm::vec3 TileVertexNormal(const TerrainTileData& tile, int col, int row,
                           const TerrainEdgeHeights* edges) noexcept {
    auto heightAt = [&tile](int c, int r) noexcept -> float {
        return tile.heights[static_cast<usize>(r) * static_cast<usize>(kTerrainTileGrid) +
                            static_cast<usize>(c)];
    };
    const float h = heightAt(col, row);
    float dhdx = 0.0f;
    if (col == 0) {
        if (edges != nullptr && edges->hasLeft) {
            dhdx = (heightAt(1, row) - edges->left[0][static_cast<std::size_t>(row)]) /
                   (2.0f * kTerrainVertexPitch);
        } else {
            dhdx = (heightAt(1, row) - h) / kTerrainVertexPitch;
        }
    } else if (col == kTerrainCellQuads) {
        if (edges != nullptr && edges->hasRight) {
            dhdx = (edges->right[0][static_cast<std::size_t>(row)] - heightAt(col - 1, row)) /
                   (2.0f * kTerrainVertexPitch);
        } else {
            dhdx = (h - heightAt(col - 1, row)) / kTerrainVertexPitch;
        }
    } else {
        dhdx = (heightAt(col + 1, row) - heightAt(col - 1, row)) / (2.0f * kTerrainVertexPitch);
    }
    float dhdz = 0.0f;
    if (row == 0) {
        if (edges != nullptr && edges->hasTop) {
            dhdz = (heightAt(col, 1) - edges->top[0][static_cast<std::size_t>(col)]) /
                   (2.0f * kTerrainVertexPitch);
        } else {
            dhdz = (heightAt(col, 1) - h) / kTerrainVertexPitch;
        }
    } else if (row == kTerrainCellQuads) {
        if (edges != nullptr && edges->hasBottom) {
            dhdz = (edges->bottom[0][static_cast<std::size_t>(col)] - heightAt(col, row - 1)) /
                   (2.0f * kTerrainVertexPitch);
        } else {
            dhdz = (h - heightAt(col, row - 1)) / kTerrainVertexPitch;
        }
    } else {
        dhdz = (heightAt(col, row + 1) - heightAt(col, row - 1)) / (2.0f * kTerrainVertexPitch);
    }
    const glm::vec3 normal{-dhdx, 1.0f, -dhdz};
    const float length = glm::length(normal);
    return length > 1.0e-6f ? normal / length : glm::vec3{0.0f, 1.0f, 0.0f};
}

} // namespace

float TerrainBrushFalloff(float distance, float radius) noexcept {
    if (!(radius > 0.0f) || !std::isfinite(radius) || !std::isfinite(distance)) {
        return 0.0f;
    }
    if (distance <= 0.0f) {
        return 1.0f;
    }
    if (!(distance < radius)) {
        return 0.0f;
    }
    const float t = distance / radius;
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

float ApplyTerrainBrushToHeight(BrushType type, float height, float neighborAverage, float falloff,
                                float strength, float dt, float flattenTarget) noexcept {
    if (!std::isfinite(falloff) || !(falloff > 0.0f) || !std::isfinite(strength) ||
        !(strength > 0.0f) || !std::isfinite(dt) || !(dt > 0.0f) || !std::isfinite(height)) {
        return height;
    }
    switch (type) {
    case BrushType::Raise:
        return height + strength * dt * falloff;
    case BrushType::Lower:
        return height - strength * dt * falloff;
    case BrushType::Smooth: {
        if (!std::isfinite(neighborAverage)) {
            return height;
        }
        const float alpha = std::clamp(strength * dt * falloff, 0.0f, 1.0f);
        return height + (neighborAverage - height) * alpha;
    }
    case BrushType::Flatten: {
        if (!std::isfinite(flattenTarget)) {
            return height;
        }
        const float alpha = std::clamp(strength * dt * falloff, 0.0f, 1.0f);
        return height + (flattenTarget - height) * alpha;
    }
    }
    return height;
}

const char* TerrainBrushTypeName(BrushType type) noexcept {
    switch (type) {
    case BrushType::Raise:
        return "抬升";
    case BrushType::Lower:
        return "降低";
    case BrushType::Smooth:
        return "平滑";
    case BrushType::Flatten:
        return "压平";
    case BrushType::PaintLayer:
        return "绘制层";
    }
    return "未知";
}

bool TerrainLayer::operator==(const TerrainLayer& other) const noexcept {
    return texturePath == other.texturePath && SameFloat(uvScale, other.uvScale);
}

bool TerrainTileData::operator==(const TerrainTileData& other) const noexcept {
    if (cell != other.cell || layerCount != other.layerCount || receiveLight != other.receiveLight) {
        return false;
    }
    if (!SameFloat(tint.r, other.tint.r) || !SameFloat(tint.g, other.tint.g) ||
        !SameFloat(tint.b, other.tint.b) || !SameFloat(tint.a, other.tint.a)) {
        return false;
    }
    for (u8 i = 0; i < layerCount; ++i) {
        if (layers[i] != other.layers[i]) {
            return false;
        }
    }
    if (std::memcmp(heights.data(), other.heights.data(), sizeof(heights)) != 0) {
        return false;
    }
    if (weights != other.weights) {
        return false;
    }
    return true;
}

bool TerrainTileData::SampleHeight(float worldX, float worldZ, float& outHeight,
                                   const CellCoord& gridOffset) const noexcept {
    const glm::vec3 origin = TileWorldOrigin(cell, gridOffset);
    const float maxX = origin.x + kWorldCellSize;
    const float maxZ = origin.z + kWorldCellSize;
    // NaN 也会因比较为 false 被拒绝；inf 同样落在闭域外。
    if (!(worldX >= origin.x && worldX <= maxX && worldZ >= origin.z && worldZ <= maxZ)) {
        return false;
    }
    const float gx = (worldX - origin.x) / kTerrainVertexPitch;
    const float gz = (worldZ - origin.z) / kTerrainVertexPitch;
    int col0 = static_cast<int>(std::floor(gx));
    int row0 = static_cast<int>(std::floor(gz));
    col0 = std::clamp(col0, 0, kTerrainCellQuads - 1);
    row0 = std::clamp(row0, 0, kTerrainCellQuads - 1);
    const float tx = std::clamp(gx - static_cast<float>(col0), 0.0f, 1.0f);
    const float tz = std::clamp(gz - static_cast<float>(row0), 0.0f, 1.0f);

    const usize rowStride = static_cast<usize>(kTerrainTileGrid);
    const usize i00 = static_cast<usize>(row0) * rowStride + static_cast<usize>(col0);
    const float h00 = heights[i00];
    const float h10 = heights[i00 + 1u];
    const float h01 = heights[i00 + rowStride];
    const float h11 = heights[i00 + rowStride + 1u];

    const float w00 = (1.0f - tx) * (1.0f - tz);
    const float w10 = tx * (1.0f - tz);
    const float w01 = (1.0f - tx) * tz;
    const float w11 = tx * tz;
    outHeight = h00 * w00 + h10 * w10 + h01 * w01 + h11 * w11;
    return true;
}

void TerrainTileData::ApplyBrush(BrushType type, float cx, float cz, float radius, float strength,
                                 float dt, const CellCoord& gridOffset) noexcept {
    if (!std::isfinite(cx) || !std::isfinite(cz) || !std::isfinite(radius) ||
        !(radius > 0.0f) || !std::isfinite(strength) || !(strength > 0.0f) ||
        !std::isfinite(dt) || !(dt > 0.0f)) {
        return;
    }
    const glm::vec3 origin = TileWorldOrigin(cell, gridOffset);
    float flattenTarget = 0.0f;
    if (type == BrushType::Flatten) {
        const float sampleX = std::clamp(cx, origin.x, origin.x + kWorldCellSize);
        const float sampleZ = std::clamp(cz, origin.z, origin.z + kWorldCellSize);
        if (!SampleHeight(sampleX, sampleZ, flattenTarget, gridOffset)) {
            return;
        }
    }
    const auto original = heights;
    auto heightAt = [&original](int col, int row) noexcept -> float {
        return original[static_cast<usize>(row) * static_cast<usize>(kTerrainTileGrid) +
                        static_cast<usize>(col)];
    };
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const usize index =
                static_cast<usize>(row) * static_cast<usize>(kTerrainTileGrid) + static_cast<usize>(col);
            const float vx = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
            const float vz = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
            const float dx = vx - cx;
            const float dz = vz - cz;
            if (!(dx * dx + dz * dz <= radius * radius)) {
                continue;
            }
            const float falloff = TerrainBrushFalloff(std::sqrt(dx * dx + dz * dz), radius);
            if (!(falloff > 0.0f)) {
                continue;
            }
            const float h = heightAt(col, row);
            float neighborAverage = h;
            if (type == BrushType::Smooth) {
                const float neighbors[4] = {
                    heightAt(std::clamp(col - 1, 0, kTerrainCellQuads), row),
                    heightAt(std::clamp(col + 1, 0, kTerrainCellQuads), row),
                    heightAt(col, std::clamp(row - 1, 0, kTerrainCellQuads)),
                    heightAt(col, std::clamp(row + 1, 0, kTerrainCellQuads)),
                };
                bool same = true;
                double sum = 0.0;
                for (const float n : neighbors) {
                    if (!SameFloat(n, h)) {
                        same = false;
                    }
                    sum += static_cast<double>(n);
                }
                neighborAverage = same ? h : static_cast<float>(sum / 4.0);
            }
            heights[index] = ApplyTerrainBrushToHeight(type, h, neighborAverage, falloff, strength, dt,
                                                       flattenTarget);
        }
    }
}

void TerrainTileData::FlattenTo(float worldX, float worldZ, float radius,
                                const CellCoord& gridOffset) noexcept {
    if (!std::isfinite(worldX) || !std::isfinite(worldZ) || !std::isfinite(radius) ||
        !(radius > 0.0f)) {
        return;
    }
    const glm::vec3 origin = TileWorldOrigin(cell, gridOffset);
    const float sampleX = std::clamp(worldX, origin.x, origin.x + kWorldCellSize);
    const float sampleZ = std::clamp(worldZ, origin.z, origin.z + kWorldCellSize);
    float target = 0.0f;
    if (!SampleHeight(sampleX, sampleZ, target, gridOffset)) {
        return;
    }
    const auto original = heights;
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const float vx = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
            const float vz = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
            const float dx = vx - worldX;
            const float dz = vz - worldZ;
            if (!(dx * dx + dz * dz <= radius * radius)) {
                continue;
            }
            const float falloff = TerrainBrushFalloff(std::sqrt(dx * dx + dz * dz), radius);
            if (!(falloff > 0.0f)) {
                continue;
            }
            const usize index =
                static_cast<usize>(row) * static_cast<usize>(kTerrainTileGrid) + static_cast<usize>(col);
            heights[index] = ApplyTerrainBrushToHeight(BrushType::Flatten, original[index], 0.0f,
                                                       falloff, 1.0f, 1.0f, target);
        }
    }
}

MeshData MakeTerrainTileMeshData(const TerrainTileData& tile, const CellCoord& gridOffset,
                                 const TerrainEdgeHeights* edges) {
    MeshData data;
    const glm::vec3 origin = TileWorldOrigin(tile.cell, gridOffset);
    data.vertices.resize(kTerrainTileVertices);
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const std::size_t index =
                static_cast<std::size_t>(row) * static_cast<std::size_t>(kTerrainTileGrid) +
                static_cast<std::size_t>(col);
            const float x = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
            const float z = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
            MeshVertex& vertex = data.vertices[index];
            vertex.position = glm::vec3{x, tile.heights[index], z};
            vertex.normal = TileVertexNormal(tile, col, row, edges);
            vertex.uv = glm::vec2{static_cast<float>(col) / static_cast<float>(kTerrainCellQuads),
                                  static_cast<float>(row) / static_cast<float>(kTerrainCellQuads)};
            vertex.weights = glm::u8vec4{
                tile.weights[index * 4u + 0u],
                tile.weights[index * 4u + 1u],
                tile.weights[index * 4u + 2u],
                tile.weights[index * 4u + 3u],
            };
        }
    }
    data.indices.reserve(static_cast<std::size_t>(kTerrainCellQuads) *
                         static_cast<std::size_t>(kTerrainCellQuads) * 6u);
    for (int row = 0; row < kTerrainCellQuads; ++row) {
        for (int col = 0; col < kTerrainCellQuads; ++col) {
            const u32 topLeft = static_cast<u32>(row * kTerrainTileGrid + col);
            const u32 topRight = topLeft + 1u;
            const u32 bottomLeft = static_cast<u32>((row + 1) * kTerrainTileGrid + col);
            const u32 bottomRight = bottomLeft + 1u;
            // 与 MakeTerrainMeshData / MakeTerrainPatchMeshData 相同的逆时针绕序与拆分。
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
