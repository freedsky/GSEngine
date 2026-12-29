#include "foundation/Terrain/TerrainLod.h"

#include <algorithm>
#include <cmath>

namespace gs {
namespace {

float SanitizeSkirtDepth(float depth) noexcept {
    if (!std::isfinite(depth)) {
        return kTerrainVertexPitch;
    }
    return std::max(0.0f, depth);
}

glm::vec3 CoarseVertexNormal(const TerrainTileData& tile, int col, int row, int n,
                             int stride, const TerrainEdgeHeights* edges) noexcept {
    auto heightAt = [&tile](int c, int r) noexcept -> float {
        return tile.heights[static_cast<usize>(r) * static_cast<usize>(kTerrainTileGrid) +
                            static_cast<usize>(c)];
    };
    const int gc = col * stride;
    const int gr = row * stride;
    const float spacing = static_cast<float>(stride) * kTerrainVertexPitch;
    const float h = heightAt(gc, gr);
    const std::size_t lod = stride <= 1 ? 0u : (stride <= 2 ? 1u : 2u);
    float dhdx = 0.0f;
    if (col == 0) {
        if (edges != nullptr && edges->hasLeft) {
            dhdx = (heightAt(gc + stride, gr) - edges->left[lod][static_cast<std::size_t>(gr)]) /
                   (2.0f * spacing);
        } else {
            dhdx = (heightAt(gc + stride, gr) - h) / spacing;
        }
    } else if (col == n - 1) {
        if (edges != nullptr && edges->hasRight) {
            dhdx = (edges->right[lod][static_cast<std::size_t>(gr)] - heightAt(gc - stride, gr)) /
                   (2.0f * spacing);
        } else {
            dhdx = (h - heightAt(gc - stride, gr)) / spacing;
        }
    } else {
        dhdx = (heightAt(gc + stride, gr) - heightAt(gc - stride, gr)) / (2.0f * spacing);
    }
    float dhdz = 0.0f;
    if (row == 0) {
        if (edges != nullptr && edges->hasTop) {
            dhdz = (heightAt(gc, gr + stride) - edges->top[lod][static_cast<std::size_t>(gc)]) /
                   (2.0f * spacing);
        } else {
            dhdz = (heightAt(gc, gr + stride) - h) / spacing;
        }
    } else if (row == n - 1) {
        if (edges != nullptr && edges->hasBottom) {
            dhdz = (edges->bottom[lod][static_cast<std::size_t>(gc)] - heightAt(gc, gr - stride)) /
                   (2.0f * spacing);
        } else {
            dhdz = (h - heightAt(gc, gr - stride)) / spacing;
        }
    } else {
        dhdz = (heightAt(gc, gr + stride) - heightAt(gc, gr - stride)) / (2.0f * spacing);
    }
    const glm::vec3 normal{-dhdx, 1.0f, -dhdz};
    const float length = glm::length(normal);
    return length > 1.0e-6f ? normal / length : glm::vec3{0.0f, 1.0f, 0.0f};
}

MeshData BuildCoarseBase(const TerrainTileData& tile, int lodLevel, const CellCoord& gridOffset,
                         const TerrainEdgeHeights* edges) {
    MeshData data;
    const int stride = TerrainLodStride(lodLevel);
    const int n = TerrainLodGridSize(lodLevel);
    const glm::vec3 origin = TileWorldOrigin(tile.cell, gridOffset);
    data.vertices.resize(static_cast<std::size_t>(n) * static_cast<std::size_t>(n));
    for (int row = 0; row < n; ++row) {
        for (int col = 0; col < n; ++col) {
            const int gc = col * stride;
            const int gr = row * stride;
            const std::size_t heightIndex =
                static_cast<std::size_t>(gr) * static_cast<std::size_t>(kTerrainTileGrid) +
                static_cast<std::size_t>(gc);
            const std::size_t index =
                static_cast<std::size_t>(row) * static_cast<std::size_t>(n) +
                static_cast<std::size_t>(col);
            MeshVertex& vertex = data.vertices[index];
            vertex.position =
                glm::vec3{origin.x + static_cast<float>(gc) * kTerrainVertexPitch,
                          tile.heights[heightIndex],
                          origin.z + static_cast<float>(gr) * kTerrainVertexPitch};
            vertex.normal = CoarseVertexNormal(tile, col, row, n, stride, edges);
            vertex.uv = glm::vec2{static_cast<float>(gc) / static_cast<float>(kTerrainCellQuads),
                                  static_cast<float>(gr) / static_cast<float>(kTerrainCellQuads)};
            vertex.weights = glm::u8vec4{
                tile.weights[heightIndex * 4u + 0u],
                tile.weights[heightIndex * 4u + 1u],
                tile.weights[heightIndex * 4u + 2u],
                tile.weights[heightIndex * 4u + 3u],
            };
        }
    }
    const int quads = n - 1;
    data.indices.reserve(static_cast<std::size_t>(quads) * static_cast<std::size_t>(quads) * 6u);
    for (int row = 0; row < quads; ++row) {
        for (int col = 0; col < quads; ++col) {
            const u32 topLeft = static_cast<u32>(row * n + col);
            const u32 topRight = topLeft + 1u;
            const u32 bottomLeft = static_cast<u32>((row + 1) * n + col);
            const u32 bottomRight = bottomLeft + 1u;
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

void AppendSkirt(const TerrainTileData& /*tile*/, int lodLevel, float skirtDepth, u32 sides,
                 MeshData& data) {
    const int n = TerrainLodGridSize(lodLevel);
    const std::size_t baseVertices = data.vertices.size();
    u32 sideCount = 0;
    for (int side = 0; side < 4; ++side) {
        if ((sides & (1u << side)) != 0u) {
            ++sideCount;
        }
    }
    data.vertices.reserve(baseVertices + static_cast<std::size_t>(sideCount) *
                                             static_cast<std::size_t>(n));
    data.indices.reserve(data.indices.size() +
                         static_cast<std::size_t>(sideCount) *
                             static_cast<std::size_t>(24 * (n - 1)));

    const auto topIndexFor = [n](int side, int i) noexcept -> u32 {
        switch (side) {
        case 0: return static_cast<u32>(i); // row 0 (−Z)
        case 1: return static_cast<u32>((n - 1) * n + i); // row n-1 (+Z)
        case 2: return static_cast<u32>(i * n); // col 0 (−X)
        default: return static_cast<u32>(i * n + (n - 1)); // col n-1 (+X)
        }
    };

    for (int side = 0; side < 4; ++side) {
        if ((sides & (1u << side)) == 0u) {
            continue;
        }
        const u32 bottomBase = static_cast<u32>(data.vertices.size());
        for (int i = 0; i < n; ++i) {
            const MeshVertex& top = data.vertices[topIndexFor(side, i)];
            MeshVertex bottom = top;
            bottom.position.y = top.position.y - skirtDepth;
            // 裙边法线取上边缘表面法线的**反向**（朝下）+ 绕序改为**朝内**：
            //   - 从地形内部/下方看（正面）：法线朝下 → 不吃太阳直射光 → 与底面同暗。
            //     （旧实现绕序朝外 + 法线朝上/水平：相邻 tile 双裙边共面重叠 z-fighting，
            //      且正面一侧不翻转、法线朝上正对太阳 → 亮黄虚线，随 LOD 级差跑动。）
            //   - 从外侧看（反面）：翻转后法线朝上 → 与顶面同亮，遮挡裂缝处观感自然。
            //   两侧 tile 的裙边两面着色一致后，共面重叠的 z-fighting 也不再可见。
            bottom.normal = -top.normal;
            data.vertices.push_back(bottom);
        }
        const bool templateA = (side == 0 || side == 3);
        for (int i = 0; i < n - 1; ++i) {
            const u32 t0 = topIndexFor(side, i);
            const u32 t1 = topIndexFor(side, i + 1);
            const u32 b0 = bottomBase + static_cast<u32>(i);
            const u32 b1 = bottomBase + static_cast<u32>(i + 1);
            if (templateA) {
                // 朝内绕序（每个三角形相对旧实现逆序）。
                data.indices.push_back(b0);
                data.indices.push_back(t1);
                data.indices.push_back(t0);
                data.indices.push_back(b0);
                data.indices.push_back(b1);
                data.indices.push_back(t1);
            } else {
                data.indices.push_back(t1);
                data.indices.push_back(b0);
                data.indices.push_back(t0);
                data.indices.push_back(b1);
                data.indices.push_back(b0);
                data.indices.push_back(t1);
            }
        }
    }
}

} // namespace

int TerrainChunkMinRing(const TerrainChunkCoord& chunk, const CellCoord& anchorCell) noexcept {
    const CellCoord minCell = TerrainChunkMinCell(chunk);
    int best = CellRingDistance(minCell, anchorCell);
    best = std::min(best, CellRingDistance(CellCoord{minCell.x + 1, minCell.y}, anchorCell));
    best = std::min(best, CellRingDistance(CellCoord{minCell.x, minCell.y + 1}, anchorCell));
    best = std::min(best, CellRingDistance(CellCoord{minCell.x + 1, minCell.y + 1}, anchorCell));
    return best;
}

TerrainLodConfig SanitizeTerrainLodConfig(TerrainLodConfig config) noexcept {
    if (config.lod0MaxRing < 0) {
        config.lod0MaxRing = 0;
    }
    if (config.lod1MaxRing < config.lod0MaxRing) {
        config.lod1MaxRing = config.lod0MaxRing;
    }
    config.skirtDepth = SanitizeSkirtDepth(config.skirtDepth);
    if (config.maxUploadsPerFrame < 1) {
        config.maxUploadsPerFrame = 1;
    }
    return config;
}

int TerrainChunkLod(const TerrainChunkCoord& chunk, const CellCoord& anchorCell,
                    const TerrainLodConfig& config) noexcept {
    if (config.forceLod0) {
        return 0;
    }
    const int ring = TerrainChunkMinRing(chunk, anchorCell);
    if (ring <= config.lod0MaxRing) {
        return 0;
    }
    if (ring <= config.lod1MaxRing) {
        return 1;
    }
    return 2;
}

int TerrainLodForCell(const CellCoord& cell, const CellCoord& anchorCell,
                      const TerrainLodConfig& config) noexcept {
    return TerrainChunkLod(TerrainChunkOf(cell), anchorCell, config);
}

int TerrainLodForCamera(const CellCoord& cell, const glm::vec3& cameraPos,
                        const TerrainLodConfig& config) noexcept {
    return TerrainLodForCell(cell, WorldToCell(cameraPos), config);
}

MeshData BuildTerrainMesh(const TerrainTileData& tile, const TerrainMeshOptions& options,
                          const CellCoord& gridOffset) {
    const int lodLevel = std::clamp(options.lodLevel, 0, kTerrainLodLevelCount - 1);
    const TerrainEdgeHeights* edges =
        (options.edges.hasLeft || options.edges.hasRight || options.edges.hasTop ||
         options.edges.hasBottom)
            ? &options.edges
            : nullptr;
    MeshData data = lodLevel == 0 ? MakeTerrainTileMeshData(tile, gridOffset, edges)
                                  : BuildCoarseBase(tile, lodLevel, gridOffset, edges);
    if (options.includeSkirt) {
        AppendSkirt(tile, lodLevel, SanitizeSkirtDepth(options.skirtDepth), options.skirtSides,
                    data);
    }
    return data;
}

TerrainCollisionMesh BuildTerrainCollisionMesh(const TerrainTileData& tile,
                                               const CellCoord& gridOffset) {
    TerrainCollisionMesh mesh;
    const glm::vec3 origin = TileWorldOrigin(tile.cell, gridOffset);
    mesh.vertices.resize(kTerrainTileVertices);
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const std::size_t index =
                static_cast<std::size_t>(row) * static_cast<std::size_t>(kTerrainTileGrid) +
                static_cast<std::size_t>(col);
            mesh.vertices[index] =
                glm::vec3{origin.x + static_cast<float>(col) * kTerrainVertexPitch,
                          tile.heights[index],
                          origin.z + static_cast<float>(row) * kTerrainVertexPitch};
        }
    }
    mesh.indices.reserve(TerrainLodBaseIndexCount(0));
    for (int row = 0; row < kTerrainCellQuads; ++row) {
        for (int col = 0; col < kTerrainCellQuads; ++col) {
            const u32 topLeft = static_cast<u32>(row * kTerrainTileGrid + col);
            const u32 topRight = topLeft + 1u;
            const u32 bottomLeft = static_cast<u32>((row + 1) * kTerrainTileGrid + col);
            const u32 bottomRight = bottomLeft + 1u;
            mesh.indices.push_back(topLeft);
            mesh.indices.push_back(bottomLeft);
            mesh.indices.push_back(topRight);
            mesh.indices.push_back(topRight);
            mesh.indices.push_back(bottomLeft);
            mesh.indices.push_back(bottomRight);
        }
    }
    return mesh;
}

} // namespace gs
