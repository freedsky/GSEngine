#include "editor/core/TerrainSelfTest.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "editor/core/HeightmapImport.h"
#include "editor/core/WorldGen.h"
#include "foundation/Terrain/TerrainCodec.h"
#include "foundation/Terrain/TerrainLod.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/PhysicsFactory.h"
#include "foundation/TerrainFixture.h"
#include "framework/physics/Collider3D.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/TerrainPatch.h"
#include "foundation/World/WorldIndex.h"
#include "foundation/World/WorldLayout.h"
#include "physics/IPhysicsWorld3D.h"
#include "physics/PhysicsSettings.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

struct TestContext {
    int checks = 0;
    int failures = 0;

    void Check(bool ok, const char* what, int line) {
        ++checks;
        if (!ok) {
            ++failures;
            std::printf("[TerrainSelfTest] FAIL (line %d): %s\n", line, what);
        }
    }
};

#define TT_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

using GridVertex = std::array<u32, 3>;

bool EqualVec3Exact(const glm::vec3& a, const glm::vec3& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool EqualVec2Exact(const glm::vec2& a, const glm::vec2& b) {
    return a.x == b.x && a.y == b.y;
}

bool SameFloatBits(float a, float b) {
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

TerrainTileData MakeFixtureTile(const CellCoord& coord, const std::string& texturePath = {},
                                float uvScale = 8.0f,
                                const glm::vec4& tint = glm::vec4{0.42f, 0.5f, 0.33f, 1.0f},
                                bool receiveLight = true) {
    TerrainTileData tile;
    tile.cell = coord;
    tile.layerCount = 1;
    tile.layers[0].texturePath = texturePath;
    tile.layers[0].uvScale = uvScale;
    for (int i = 1; i < 4; ++i) {
        tile.layers[i].texturePath.clear();
        tile.layers[i].uvScale = 0.0f;
    }
    tile.tint = tint;
    tile.receiveLight = receiveLight;
    const glm::vec3 origin = CellOrigin(coord);
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const std::size_t index =
                static_cast<std::size_t>(row) * static_cast<std::size_t>(kTerrainTileGrid) +
                static_cast<std::size_t>(col);
            const float x = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
            const float z = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
            tile.heights[index] = TerrainHeight(x, z);
            tile.weights[index * 4u] = 255;
        }
    }
    return tile;
}

// ---- 切分结构与整幅一致性 ------------------------------------------------------

void TestSplitAndMeshEquality(TestContext& t) {
    const MeshData whole = MakeTerrainMeshData();
    const int gridSize = kTerrainGridSize;
    TT_CHECK(t, static_cast<int>(whole.vertices.size()) == gridSize * gridSize);

    const std::vector<TerrainPatchCell> patches = SplitTerrainFixtureIntoPatches();
    TT_CHECK(t, patches.size() == 16);

    // cell 覆盖 = 夹具定义域 [-32,32] 对应的 4×4 cell（x,y ∈ [-2,1]），按 (y,x) 升序。
    std::set<std::pair<int, int>> coords;
    bool sorted = true;
    for (std::size_t i = 0; i < patches.size(); ++i) {
        const CellCoord& c = patches[i].coord;
        coords.emplace(c.x, c.y);
        if (i > 0 && !(patches[i - 1].coord < c)) {
            sorted = false;
        }
    }
    TT_CHECK(t, sorted);
    bool coverageOk = coords.size() == 16;
    for (int y = -2; y <= 1; ++y) {
        for (int x = -2; x <= 1; ++x) {
            coverageOk = coverageOk && coords.contains({x, y});
        }
    }
    TT_CHECK(t, coverageOk);

    std::vector<bool> seenVertex(static_cast<std::size_t>(gridSize) * static_cast<std::size_t>(gridSize),
                                 false);
    std::vector<GridVertex> patchTriangles;
    std::size_t patchVertexSum = 0;
    std::size_t patchQuadSum = 0;
    bool meshExact = true;
    bool shapeOk = true;

    for (const TerrainPatchCell& cell : patches) {
        const TerrainPatch& patch = cell.patch;
        shapeOk = shapeOk && patch.HasValidShape();
        const int cols = static_cast<int>(patch.cols);
        const int rows = static_cast<int>(patch.rows);
        patchVertexSum += static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows);
        patchQuadSum += static_cast<std::size_t>(cols - 1) * static_cast<std::size_t>(rows - 1);

        const MeshData mesh = MakeTerrainPatchMeshData(patch);
        if (mesh.vertices.size() != static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows)) {
            meshExact = false;
            continue;
        }
        if (mesh.indices.size() !=
            static_cast<std::size_t>(cols - 1) * static_cast<std::size_t>(rows - 1) * 6u) {
            meshExact = false;
            continue;
        }
        // 顶点：位置 / 高度 / 法线 / UV 与整幅网格对应 (col,row) 逐位一致。
        for (int row = 0; row < rows; ++row) {
            for (int col = 0; col < cols; ++col) {
                const int globalCol = static_cast<int>(patch.startCol) + col;
                const int globalRow = static_cast<int>(patch.startRow) + row;
                const std::size_t patchIndex =
                    static_cast<std::size_t>(row) * static_cast<std::size_t>(cols) +
                    static_cast<std::size_t>(col);
                const std::size_t globalIndex =
                    static_cast<std::size_t>(globalRow) * static_cast<std::size_t>(gridSize) +
                    static_cast<std::size_t>(globalCol);
                const MeshVertex& pv = mesh.vertices[patchIndex];
                const MeshVertex& wv = whole.vertices[globalIndex];
                if (pv.position.y != patch.heights[patchIndex]) {
                    meshExact = false;
                }
                if (!EqualVec3Exact(pv.position, wv.position) ||
                    !EqualVec3Exact(pv.normal, wv.normal) || !EqualVec2Exact(pv.uv, wv.uv)) {
                    meshExact = false;
                }
                seenVertex[globalIndex] = true;
            }
        }
        // 三角形：patch 局部索引映射回全局顶点 → 与整幅网格的三角形序列逐项一致。
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            GridVertex tri{};
            for (int k = 0; k < 3; ++k) {
                const u32 local = mesh.indices[i + static_cast<std::size_t>(k)];
                const int localRow = static_cast<int>(local) / cols;
                const int localCol = static_cast<int>(local) % cols;
                tri[static_cast<std::size_t>(k)] =
                    static_cast<u32>((static_cast<int>(patch.startRow) + localRow) * gridSize +
                                     static_cast<int>(patch.startCol) + localCol);
            }
            patchTriangles.push_back(tri);
        }
    }
    TT_CHECK(t, shapeOk);
    TT_CHECK(t, meshExact);

    // 三角形总集合 = 整幅网格：整幅三角形按相同规则换算成 grid 三元组。
    std::vector<GridVertex> wholeTriangles;
    wholeTriangles.reserve(whole.indices.size() / 3);
    for (std::size_t i = 0; i + 2 < whole.indices.size(); i += 3) {
        wholeTriangles.push_back(GridVertex{whole.indices[i], whole.indices[i + 1],
                                            whole.indices[i + 2]});
    }
    TT_CHECK(t, wholeTriangles.size() == 2u * 511u * 511u);
    TT_CHECK(t, patchQuadSum == 511u * 511u);
    TT_CHECK(t, patchTriangles.size() == wholeTriangles.size());
    std::sort(patchTriangles.begin(), patchTriangles.end());
    std::sort(wholeTriangles.begin(), wholeTriangles.end());
    TT_CHECK(t, patchTriangles == wholeTriangles);

    // 顶点覆盖：全部 512² 全局顶点至少被一个 patch 含到；共享边界导致合计 > 原网格。
    bool allSeen = true;
    for (const bool v : seenVertex) {
        allSeen = allSeen && v;
    }
    TT_CHECK(t, allSeen);
    TT_CHECK(t, patchVertexSum > static_cast<std::size_t>(gridSize) * gridSize);
    // 共享边界（4×4 patch，3 条内部竖缝 + 3 条内部横缝）：
    //   每条竖缝两侧各存一份 512 顶点行（+3×512），横缝同理（+3×512）；
    //   3×3 个缝交叉顶点被 4 个 patch 共用、即再多算 1 次（+9）→ 合计 3081。
    TT_CHECK(t, patchVertexSum - static_cast<std::size_t>(gridSize) * gridSize == 3081u);
}

// ---- M17.0 地形 tile 口径（1 tile = 1 cell = 16 m，17×17 顶点）-----------------

void TestTerrainTileMetrics(TestContext& t) {
    TT_CHECK(t, kTerrainGrid == 17);
    TT_CHECK(t, kTerrainVertexPitch == 1.0f);
    TT_CHECK(t, kTerrainCellQuads == 16);
    TT_CHECK(t, static_cast<float>(kTerrainCellQuads) * kTerrainVertexPitch == kWorldCellSize);
    TT_CHECK(t, kTerrainTileVertices == 289u);
    TT_CHECK(t, kTerrainGrid % 2 == 1); // 中心顶点 (8,8) 存在

    const std::vector<TerrainPatchCell> patches = SplitTerrainFixtureIntoPatches();
    TT_CHECK(t, patches.size() == 16);

    std::map<std::pair<int, int>, const TerrainPatchCell*> byCoord;
    for (const TerrainPatchCell& cell : patches) {
        byCoord[{cell.coord.x, cell.coord.y}] = &cell;
    }
    bool aligned = true;
    bool heightsFinite = true;
    bool boundarySameXZ = true;
    bool boundarySameHeight = true;
    const std::pair<int, int> neighbors[2] = {{1, 0}, {0, 1}};
    for (const TerrainPatchCell& cell : patches) {
        const glm::vec3 origin = CellOrigin(cell.coord);
        if (WorldToCell(origin.x, origin.z) != cell.coord) {
            aligned = false;
        }
        // 17×17 顶点覆盖 [origin, origin + 16]²，最外列/行正落在 cell 边界上。
        const float cornerX =
            origin.x + static_cast<float>(kTerrainGrid - 1) * kTerrainVertexPitch;
        const float cornerZ =
            origin.z + static_cast<float>(kTerrainGrid - 1) * kTerrainVertexPitch;
        const glm::vec2 minXZ = CellMinXZ(cell.coord);
        const glm::vec2 maxXZ = CellMaxXZ(cell.coord);
        if (cornerX != maxXZ.x || cornerZ != maxXZ.y) {
            aligned = false;
        }
        // 奇数 17 → 中心顶点 (8,8) 落在 tile 几何中心（含负坐标 cell）。
        const float centerX =
            origin.x + static_cast<float>(kTerrainGrid / 2) * kTerrainVertexPitch;
        const float centerZ =
            origin.z + static_cast<float>(kTerrainGrid / 2) * kTerrainVertexPitch;
        if (centerX != (minXZ.x + maxXZ.x) * 0.5f || centerZ != (minXZ.y + maxXZ.y) * 0.5f) {
            aligned = false;
        }
        for (int row = 0; row < kTerrainGrid; ++row) {
            for (int col = 0; col < kTerrainGrid; ++col) {
                const float x = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
                const float z = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
                if (!std::isfinite(TerrainHeight(x, z))) {
                    heightsFinite = false;
                }
            }
        }
        // 右/上方相邻 tile 的重复边界：左 tile 末列 == 右 tile 首列，采样高度逐位相等。
        for (const auto& [dx, dz] : neighbors) {
            const auto it = byCoord.find({cell.coord.x + dx, cell.coord.y + dz});
            if (it == byCoord.end()) {
                continue;
            }
            const glm::vec3 nOrigin = CellOrigin(it->second->coord);
            for (int k = 0; k < kTerrainGrid; ++k) {
                float leftX = origin.x + static_cast<float>(kTerrainGrid - 1) * kTerrainVertexPitch;
                float leftZ = origin.z + static_cast<float>(kTerrainGrid - 1) * kTerrainVertexPitch;
                float rightX = nOrigin.x;
                float rightZ = nOrigin.z;
                if (dx != 0) {
                    leftZ = origin.z + static_cast<float>(k) * kTerrainVertexPitch;
                    rightZ = nOrigin.z + static_cast<float>(k) * kTerrainVertexPitch;
                } else {
                    leftX = origin.x + static_cast<float>(k) * kTerrainVertexPitch;
                    rightX = nOrigin.x + static_cast<float>(k) * kTerrainVertexPitch;
                }
                if (leftX != rightX || leftZ != rightZ) {
                    boundarySameXZ = false;
                }
                if (TerrainHeight(leftX, leftZ) != TerrainHeight(rightX, rightZ)) {
                    boundarySameHeight = false;
                }
            }
        }
    }
    TT_CHECK(t, aligned);
    TT_CHECK(t, heightsFinite);
    TT_CHECK(t, boundarySameXZ);
    TT_CHECK(t, boundarySameHeight);
}

// ---- TERRAIN 段编解码 -----------------------------------------------------------

void TestTerrainEncodeDecode(TestContext& t) {
    const std::vector<TerrainPatchCell> patches = SplitTerrainFixtureIntoPatches();
    TT_CHECK(t, !patches.empty());
    if (patches.empty()) {
        return;
    }
    const TerrainPatch& source = patches.front().patch;
    const std::vector<u8> bytes = EncodeTerrainPatch(source);
    TT_CHECK(t, !bytes.empty());

    // 规范编码确定性。
    TT_CHECK(t, EncodeTerrainPatch(source) == bytes);

    TerrainPatch decoded;
    std::string error;
    TT_CHECK(t, DecodeTerrainPatch(bytes, decoded, &error));
    TT_CHECK(t, error.empty());
    TT_CHECK(t, decoded.globalGridSize == source.globalGridSize);
    TT_CHECK(t, decoded.startCol == source.startCol && decoded.startRow == source.startRow);
    TT_CHECK(t, decoded.cols == source.cols && decoded.rows == source.rows);
    TT_CHECK(t, decoded.extent == source.extent);
    TT_CHECK(t, decoded.material.tint == source.material.tint);
    TT_CHECK(t, decoded.material.receiveLight == source.material.receiveLight);
    TT_CHECK(t, decoded.material.texturePath == source.material.texturePath);
    TT_CHECK(t, decoded.heights.size() == source.heights.size());
    bool heightsEqual = decoded.heights.size() == source.heights.size();
    if (heightsEqual) {
        heightsEqual = std::memcmp(decoded.heights.data(), source.heights.data(),
                                   source.heights.size() * sizeof(float)) == 0;
    }
    TT_CHECK(t, heightsEqual);

    // 带材质字段往返。
    TerrainPatch withMaterial = source;
    withMaterial.material.texturePath = "textures/terrain/grass.png";
    withMaterial.material.tint = glm::vec4{0.25f, 0.5f, 0.75f, 0.9f};
    withMaterial.material.receiveLight = false;
    const std::vector<u8> materialBytes = EncodeTerrainPatch(withMaterial);
    TerrainPatch materialDecoded;
    TT_CHECK(t, DecodeTerrainPatch(materialBytes, materialDecoded, &error));
    TT_CHECK(t, materialDecoded.material.texturePath == "textures/terrain/grass.png");
    TT_CHECK(t, materialDecoded.material.tint == withMaterial.material.tint);
    TT_CHECK(t, materialDecoded.material.receiveLight == false);

    // 坏包拒载：out 保持原样、error 非空。
    TerrainPatch sentinel = source;
    sentinel.startCol = 7;
    sentinel.heights[0] = 123.5f;
    const auto expectReject = [&](const std::vector<u8>& bad) {
        TerrainPatch out = sentinel;
        std::string msg;
        const bool ok = DecodeTerrainPatch(bad, out, &msg);
        const bool unchanged =
            out.startCol == sentinel.startCol && out.heights.size() == sentinel.heights.size() &&
            out.heights[0] == sentinel.heights[0];
        return !ok && !msg.empty() && unchanged;
    };

    std::vector<u8> bad;
    TT_CHECK(t, expectReject(bad)); // 空
    bad.assign(bytes.begin(), bytes.begin() + 10);
    TT_CHECK(t, expectReject(bad)); // 头不足
    bad = bytes;
    bad[0] = 2; // 版本
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    bad[2] = 1; // flags
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    bad[14] = 1; // reserved
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    bad[10] = 1; // cols = 1
    bad[11] = 0;
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    bad[6] = 0xFF; // startCol 超界
    bad[7] = 0xFF;
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    {
        const float negative = -1.0f;
        std::memcpy(bad.data() + 16, &negative, sizeof(float));
    }
    TT_CHECK(t, expectReject(bad)); // extent 非正
    bad = bytes;
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        std::memcpy(bad.data() + 20, &nan, sizeof(float));
    }
    TT_CHECK(t, expectReject(bad)); // tint NaN
    bad = bytes;
    bad[36] = 2; // receiveLight
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    {
        const u32 huge = 0xFFFFu;
        std::memcpy(bad.data() + 40, &huge, sizeof(u32));
    }
    TT_CHECK(t, expectReject(bad)); // 贴图路径长度越界/过长
    bad = bytes;
    bad.resize(bad.size() - 4);
    TT_CHECK(t, expectReject(bad)); // 高度截断
    bad = bytes;
    bad.push_back(0);
    TT_CHECK(t, expectReject(bad)); // 尾部多余字节
    bad = bytes;
    {
        const u32 nanBits = 0x7FC00000u;
        std::memcpy(bad.data() + bad.size() - 4, &nanBits, sizeof(u32));
    }
    TT_CHECK(t, expectReject(bad)); // 高度 NaN

    // 空 patch 编码拒绝。
    TerrainPatch emptyPatch;
    TT_CHECK(t, EncodeTerrainPatch(emptyPatch).empty());
}

// ---- GSCP 包内携带 TERRAIN + ENTITIES -----------------------------------------

void TestTerrainInsidePackage(TestContext& t) {
    const std::vector<TerrainPatchCell> patches = SplitTerrainFixtureIntoPatches();
    TT_CHECK(t, !patches.empty());
    if (patches.empty()) {
        return;
    }
    const std::vector<u8> terrainBytes = EncodeTerrainPatch(patches.front().patch);
    TT_CHECK(t, !terrainBytes.empty());

    CellPackage package;
    package.coord = patches.front().coord;
    package.boundsMin = CellMinXZ(package.coord);
    package.boundsMax = CellMaxXZ(package.coord);
    package.SetSegment(CellSegmentType::Terrain, terrainBytes);
    const std::string fragment = "{\"version\":2,\"entities\":[]}";
    package.SetSegment(CellSegmentType::Entities,
                       std::vector<u8>(fragment.begin(), fragment.end()));
    const std::vector<u8> encoded = package.Encode();
    TT_CHECK(t, !encoded.empty());

    CellPackage decoded;
    std::string error;
    TT_CHECK(t, CellPackage::Decode(encoded, decoded, &error));
    const CellSegment* terrainSegment = decoded.Find(CellSegmentType::Terrain);
    TT_CHECK(t, terrainSegment != nullptr);
    if (terrainSegment != nullptr) {
        TT_CHECK(t, terrainSegment->payload == terrainBytes);
        TerrainPatch patch;
        TT_CHECK(t, DecodeTerrainPatch(terrainSegment->payload, patch, &error));
        TT_CHECK(t, patch.cols == patches.front().patch.cols &&
                       patch.rows == patches.front().patch.rows);
    }
    TT_CHECK(t, decoded.Find(CellSegmentType::Entities) != nullptr);

    // M17.1：v2 tile 进包往返（解码器兼容分派）。
    TerrainTileData v2Tile = MakeFixtureTile(patches.front().coord, "textures/terrain/v2.png");
    const std::vector<u8> v2Bytes = EncodeTerrainTile(v2Tile);
    TT_CHECK(t, !v2Bytes.empty());
    CellPackage v2Package;
    v2Package.coord = v2Tile.cell;
    v2Package.boundsMin = CellMinXZ(v2Tile.cell);
    v2Package.boundsMax = CellMaxXZ(v2Tile.cell);
    v2Package.SetSegment(CellSegmentType::Terrain, v2Bytes);
    v2Package.SetSegment(CellSegmentType::Entities,
                         std::vector<u8>(fragment.begin(), fragment.end()));
    const std::vector<u8> v2Encoded = v2Package.Encode();
    CellPackage v2Decoded;
    TT_CHECK(t, CellPackage::Decode(v2Encoded, v2Decoded, &error));
    const CellSegment* v2Segment = v2Decoded.Find(CellSegmentType::Terrain);
    TT_CHECK(t, v2Segment != nullptr);
    if (v2Segment != nullptr) {
        TT_CHECK(t, v2Segment->payload == v2Bytes);
        TerrainTileData decodedTile;
        TT_CHECK(t, DecodeTerrainTile(v2Segment->payload, decodedTile, &error));
        TT_CHECK(t, decodedTile == v2Tile);
        TT_CHECK(t, decodedTile.cell == v2Tile.cell);
    }
}

// ---- M17.1 地形数据 v2：SampleHeight / 构网 ---------------------------------------

void TestTerrainTileSample(TestContext& t) {
    TT_CHECK(t, kTerrainTileGrid == kTerrainGrid && kTerrainTileGrid == 17);
    TT_CHECK(t, kTerrainTileCells == 16);
    TT_CHECK(t, kTerrainTileHeightCount == 289u);
    TT_CHECK(t, kTerrainTileWeightCount == 1156u);
    TT_CHECK(t, TerrainLayer{}.uvScale == 8.0f);

    // 线性高度场：双线性插值对线性函数精确（可手算期望值）。
    TerrainTileData linear;
    linear.cell = CellCoord{0, 0};
    linear.layerCount = 1;
    linear.layers[0].uvScale = 8.0f;
    linear.weights.fill(0);
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const std::size_t index =
                static_cast<std::size_t>(row) * static_cast<std::size_t>(kTerrainTileGrid) +
                static_cast<std::size_t>(col);
            linear.heights[index] = static_cast<float>(2 * col + 3 * row);
            linear.weights[index * 4u] = 255;
        }
    }
    const glm::vec3 origin0 = CellOrigin(linear.cell);
    float out = 0.0f;
    TT_CHECK(t, linear.SampleHeight(origin0.x + 8.0f, origin0.z + 3.0f, out));
    TT_CHECK(t, SameFloatBits(out, linear.heights[3 * 17 + 8]));
    TT_CHECK(t, linear.SampleHeight(origin0.x + 0.5f, origin0.z + 0.25f, out));
    TT_CHECK(t, std::fabs(out - 1.75f) < 1.0e-4f);
    TT_CHECK(t, linear.SampleHeight(origin0.x + 3.25f, origin0.z + 14.75f, out));
    TT_CHECK(t, std::fabs(out - 50.75f) < 1.0e-3f);
    TT_CHECK(t, linear.SampleHeight(origin0.x + 16.0f, origin0.z + 16.0f, out));
    TT_CHECK(t, SameFloatBits(out, linear.heights[16 * 17 + 16]));
    TT_CHECK(t, linear.SampleHeight(origin0.x + 16.0f, origin0.z + 0.0f, out));
    TT_CHECK(t, SameFloatBits(out, linear.heights[16]));

    float sentinel = 777.0f;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    TT_CHECK(t, !linear.SampleHeight(origin0.x - 0.001f, origin0.z, sentinel));
    TT_CHECK(t, sentinel == 777.0f);
    TT_CHECK(t, !linear.SampleHeight(origin0.x + 16.001f, origin0.z, sentinel));
    TT_CHECK(t, !linear.SampleHeight(origin0.x, origin0.z - 0.001f, sentinel));
    TT_CHECK(t, !linear.SampleHeight(origin0.x, origin0.z + 16.001f, sentinel));
    TT_CHECK(t, !linear.SampleHeight(nan, origin0.z, sentinel));
    TT_CHECK(t, !linear.SampleHeight(origin0.x, nan, sentinel));
    TT_CHECK(t, !linear.SampleHeight(inf, origin0.z, sentinel));
    TT_CHECK(t, sentinel == 777.0f);

    // 夹具 16 个 tile（含负 cell）：网格点精确、边界样本、跨 tile 共享边逐位一致。
    std::map<std::pair<int, int>, TerrainTileData> tiles;
    for (int y = -2; y <= 1; ++y) {
        for (int x = -2; x <= 1; ++x) {
            tiles[{x, y}] = MakeFixtureTile(CellCoord{x, y});
        }
    }
    const TerrainTileData& neg = tiles[{-2, -2}];
    TT_CHECK(t, neg.SampleHeight(-32.0f, -32.0f, out));
    TT_CHECK(t, SameFloatBits(out, neg.heights[0]));
    TT_CHECK(t, neg.SampleHeight(-16.0f, -16.0f, out));
    TT_CHECK(t, SameFloatBits(out, neg.heights[16 * 17 + 16]));
    TT_CHECK(t, neg.SampleHeight(-24.0f, -24.0f, out));
    TT_CHECK(t, std::fabs(out - TerrainHeight(-24.0f, -24.0f)) < 0.05f);
    TT_CHECK(t, !neg.SampleHeight(-32.001f, -32.0f, sentinel));
    TT_CHECK(t, sentinel == 777.0f);

    bool gridExact = true;
    bool boundaryBitwise = true;
    bool boundaryMatchesHeight = true;
    for (int y = -2; y <= 1; ++y) {
        for (int x = -2; x <= 1; ++x) {
            const TerrainTileData& tile = tiles[{x, y}];
            const glm::vec3 origin = CellOrigin(tile.cell);
            for (int row = 0; row < kTerrainTileGrid; ++row) {
                for (int col = 0; col < kTerrainTileGrid; ++col) {
                    const float wx = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
                    const float wz = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
                    float h = 0.0f;
                    if (!tile.SampleHeight(wx, wz, h) ||
                        !SameFloatBits(h, tile.heights[static_cast<std::size_t>(row) * 17u +
                                                         static_cast<std::size_t>(col)])) {
                        gridExact = false;
                    }
                }
            }
            const auto rightIt = tiles.find({x + 1, y});
            if (rightIt != tiles.end()) {
                const TerrainTileData& right = rightIt->second;
                const float bx = origin.x + kWorldCellSize;
                for (int k = 0; k < kTerrainTileGrid; ++k) {
                    const float wz = origin.z + static_cast<float>(k) * kTerrainVertexPitch;
                    float hl = 0.0f;
                    float hr = 0.0f;
                    const bool okl = tile.SampleHeight(bx, wz, hl);
                    const bool okr = right.SampleHeight(bx, wz, hr);
                    if (!okl || !okr || !SameFloatBits(hl, hr)) {
                        boundaryBitwise = false;
                    }
                    if (!SameFloatBits(hl, tile.heights[static_cast<std::size_t>(k) * 17u + 16u]) ||
                        !SameFloatBits(hr, right.heights[static_cast<std::size_t>(k) * 17u])) {
                        boundaryMatchesHeight = false;
                    }
                }
            }
            const auto upIt = tiles.find({x, y + 1});
            if (upIt != tiles.end()) {
                const TerrainTileData& up = upIt->second;
                const float bz = origin.z + kWorldCellSize;
                for (int k = 0; k < kTerrainTileGrid; ++k) {
                    const float wx = origin.x + static_cast<float>(k) * kTerrainVertexPitch;
                    float hl = 0.0f;
                    float hu = 0.0f;
                    const bool okl = tile.SampleHeight(wx, bz, hl);
                    const bool oku = up.SampleHeight(wx, bz, hu);
                    if (!okl || !oku || !SameFloatBits(hl, hu)) {
                        boundaryBitwise = false;
                    }
                    if (!SameFloatBits(hl,
                                       tile.heights[16u * 17u + static_cast<std::size_t>(k)]) ||
                        !SameFloatBits(hu, up.heights[static_cast<std::size_t>(k)])) {
                        boundaryMatchesHeight = false;
                    }
                }
            }
        }
    }
    TT_CHECK(t, gridExact);
    TT_CHECK(t, boundaryBitwise);
    TT_CHECK(t, boundaryMatchesHeight);

    // 双线性误差 ≤ 理论界：界 = (pitch²/8) * (max|f_xx| + max|f_zz|)，二阶导数在域内采样后放宽 1.5 倍。
    float maxFxx = 0.0f;
    float maxFzz = 0.0f;
    const float eps = 0.05f;
    for (float z = -32.0f; z <= 32.0f; z += 0.25f) {
        for (float x = -32.0f; x <= 32.0f; x += 0.25f) {
            const float c = TerrainHeight(x, z);
            maxFxx = std::max(maxFxx, std::fabs((TerrainHeight(x + eps, z) - 2.0f * c +
                                                 TerrainHeight(x - eps, z)) /
                                                (eps * eps)));
            maxFzz = std::max(maxFzz, std::fabs((TerrainHeight(x, z + eps) - 2.0f * c +
                                                 TerrainHeight(x, z - eps)) /
                                                (eps * eps)));
        }
    }
    const float bound =
        1.5f * (kTerrainVertexPitch * kTerrainVertexPitch / 8.0f) * (maxFxx + maxFzz);
    TT_CHECK(t, std::isfinite(bound) && bound > 0.0f);
    float maxError = 0.0f;
    const float offsets[3][2] = {{0.5f, 0.5f}, {0.25f, 0.75f}, {0.75f, 0.25f}};
    for (int y = -2; y <= 1; ++y) {
        for (int x = -2; x <= 1; ++x) {
            const TerrainTileData& tile = tiles[{x, y}];
            const glm::vec3 origin = CellOrigin(tile.cell);
            for (int row = 0; row < kTerrainTileCells; ++row) {
                for (int col = 0; col < kTerrainTileCells; ++col) {
                    for (const auto& offset : offsets) {
                        const float wx = origin.x + static_cast<float>(col) + offset[0];
                        const float wz = origin.z + static_cast<float>(row) + offset[1];
                        float h = 0.0f;
                        if (tile.SampleHeight(wx, wz, h)) {
                            maxError = std::max(maxError, std::fabs(h - TerrainHeight(wx, wz)));
                        }
                    }
                }
            }
        }
    }
    TT_CHECK(t, maxError <= bound);
    TT_CHECK(t, maxError <= 0.2f); // 夹具实际误差（理论界约 0.3 m）

    // 构网：17×17 顶点 / 16×16×2 三角形；世界坐标、UV 局部 0..1、法线单位、绕序与 v1 一致。
    const TerrainTileData& meshTile = tiles[{-1, -1}];
    const MeshData mesh = MakeTerrainTileMeshData(meshTile);
    TT_CHECK(t, mesh.vertices.size() == kTerrainTileVertices);
    TT_CHECK(t, mesh.indices.size() == static_cast<std::size_t>(kTerrainCellQuads) * 16u * 6u);
    const glm::vec3 meshOrigin = CellOrigin(meshTile.cell);
    bool positionsOk = true;
    bool uvsOk = true;
    bool normalsOk = true;
    bool indicesOk = true;
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const std::size_t index =
                static_cast<std::size_t>(row) * 17u + static_cast<std::size_t>(col);
            const MeshVertex& vertex = mesh.vertices[index];
            if (vertex.position.x != meshOrigin.x + static_cast<float>(col) ||
                vertex.position.y != meshTile.heights[index] ||
                vertex.position.z != meshOrigin.z + static_cast<float>(row)) {
                positionsOk = false;
            }
            if (vertex.uv.x != static_cast<float>(col) / 16.0f ||
                vertex.uv.y != static_cast<float>(row) / 16.0f) {
                uvsOk = false;
            }
            if (!std::isfinite(vertex.normal.x) || !std::isfinite(vertex.normal.y) ||
                !std::isfinite(vertex.normal.z) || vertex.normal.y <= 0.0f ||
                std::fabs(glm::length(vertex.normal) - 1.0f) > 1.0e-4f) {
                normalsOk = false;
            }
        }
    }
    for (const u32 idx : mesh.indices) {
        if (idx >= kTerrainTileVertices) {
            indicesOk = false;
        }
    }
    TT_CHECK(t, positionsOk);
    TT_CHECK(t, uvsOk);
    TT_CHECK(t, normalsOk);
    TT_CHECK(t, indicesOk);
    const u32 firstSix[6] = {0u, 17u, 1u, 1u, 17u, 18u};
    bool windingOk = true;
    for (std::size_t i = 0; i < 6; ++i) {
        if (mesh.indices[i] != firstSix[i]) {
            windingOk = false;
        }
    }
    TT_CHECK(t, windingOk);
}

// ---- M17.1 地形数据 v2：编解码往返与坏数据拒载 -------------------------------------

void TestTerrainCodecV2(TestContext& t) {
    const std::string path = "textures/terrain/grass.png";
    TerrainTileData source = MakeFixtureTile(CellCoord{-2, -2}, path, 8.0f,
                                             glm::vec4{0.25f, 0.5f, 0.75f, 0.9f}, false);
    const std::vector<u8> bytes = EncodeTerrainTile(source);
    const std::size_t expectedSize =
        kTerrainTileHeaderSize + path.size() + kTerrainTileHeightBytes + kTerrainTileWeightBytes;
    TT_CHECK(t, bytes.size() == expectedSize);
    TT_CHECK(t, EncodeTerrainTile(source) == bytes);

    // 固定 68 B 头关键字段（小端）。
    bool headerOk = true;
    if (bytes.size() >= kTerrainTileHeaderSize) {
        headerOk = headerOk && bytes[0] == 2u && bytes[1] == 0u; // version=2
        headerOk = headerOk && bytes[2] == 0u && bytes[3] == 0u; // flags=0
        headerOk = headerOk && bytes[4] == 17u && bytes[5] == 0u; // grid=17
        headerOk = headerOk && bytes[6] == 1u;                    // layerCount=1
        headerOk = headerOk && bytes[7] == 0u;                    // receiveLight=false
        headerOk = headerOk && bytes[8] == 0xFEu && bytes[9] == 0xFFu &&
                   bytes[10] == 0xFFu && bytes[11] == 0xFFu; // cellX=-2
        headerOk = headerOk && bytes[12] == 0xFEu && bytes[13] == 0xFFu &&
                   bytes[14] == 0xFFu && bytes[15] == 0xFFu; // cellY=-2
        headerOk = headerOk && bytes[16] == 0x00u && bytes[17] == 0x00u &&
                   bytes[18] == 0x80u && bytes[19] == 0x41u; // cellSize=16.0
        u32 lenBits = 0;
        std::memcpy(&lenBits, bytes.data() + 36, sizeof(u32));
        float uvScale = 0.0f;
        std::memcpy(&uvScale, bytes.data() + 40, sizeof(float));
        headerOk = headerOk && lenBits == path.size() && SameFloatBits(uvScale, 8.0f);
        bool unusedZero = true;
        for (std::size_t i = 44; i < kTerrainTileHeaderSize; ++i) {
            if (bytes[i] != 0u) {
                unusedZero = false;
            }
        }
        headerOk = headerOk && unusedZero;
    }
    TT_CHECK(t, headerOk);

    TerrainTileData decoded;
    std::string error;
    TT_CHECK(t, DecodeTerrainTile(bytes, decoded, &error));
    TT_CHECK(t, error.empty());
    TT_CHECK(t, decoded == source);
    TT_CHECK(t, EncodeTerrainTile(decoded) == bytes); // 逐字节往返

    // 4 层材质（含空路径的已用层）+ 不同 uvScale + 每顶点不同权重分布。
    TerrainTileData multi = MakeFixtureTile(CellCoord{1, -2}, "a.png", 1.0f);
    multi.layerCount = 4;
    multi.layers[0].texturePath = "a.png";
    multi.layers[0].uvScale = 1.0f;
    multi.layers[1].texturePath = "textures/b.png";
    multi.layers[1].uvScale = 2.5f;
    multi.layers[2].texturePath.clear();
    multi.layers[2].uvScale = 4.0f;
    multi.layers[3].texturePath = "textures/d.png";
    multi.layers[3].uvScale = 16.0f;
    multi.weights.fill(0);
    for (std::size_t v = 0; v < kTerrainTileVertices; ++v) {
        multi.weights[v * 4u + 0u] = static_cast<u8>(v % 50u);
        multi.weights[v * 4u + 1u] = 50u;
        multi.weights[v * 4u + 2u] = 100u;
        multi.weights[v * 4u + 3u] = 50u;
    }
    const std::vector<u8> multiBytes = EncodeTerrainTile(multi);
    TT_CHECK(t, !multiBytes.empty());
    TerrainTileData multiDecoded;
    TT_CHECK(t, DecodeTerrainTile(multiBytes, multiDecoded, &error));
    TT_CHECK(t, multiDecoded == multi);
    TT_CHECK(t, EncodeTerrainTile(multiDecoded) == multiBytes);

    // layerCount=0：无材质、权重全 0。
    TerrainTileData zeroLayers = MakeFixtureTile(CellCoord{0, 1});
    zeroLayers.layerCount = 0;
    zeroLayers.layers[0].texturePath.clear();
    for (int i = 0; i < 4; ++i) {
        zeroLayers.layers[i].texturePath.clear();
        zeroLayers.layers[i].uvScale = 0.0f;
    }
    zeroLayers.weights.fill(0);
    const std::vector<u8> zeroBytes = EncodeTerrainTile(zeroLayers);
    TT_CHECK(t, zeroBytes.size() == kTerrainTileHeaderSize + kTerrainTileHeightBytes +
                                            kTerrainTileWeightBytes);
    TerrainTileData zeroDecoded;
    TT_CHECK(t, DecodeTerrainTile(zeroBytes, zeroDecoded, &error));
    TT_CHECK(t, zeroDecoded == zeroLayers);
    TT_CHECK(t, zeroDecoded.layerCount == 0u);

    // layerCount=1 且空贴图路径（world_demo 默认）合法。
    TerrainTileData emptyPathTile = MakeFixtureTile(CellCoord{-1, 0});
    const std::vector<u8> emptyPathBytes = EncodeTerrainTile(emptyPathTile);
    TerrainTileData emptyPathDecoded;
    TT_CHECK(t, !emptyPathBytes.empty());
    TT_CHECK(t, DecodeTerrainTile(emptyPathBytes, emptyPathDecoded, &error));
    TT_CHECK(t, emptyPathDecoded == emptyPathTile);

    // 单路径长度边界：4096 合法、4097 编码拒绝。
    TerrainTileData maxPath = MakeFixtureTile(CellCoord{0, 0});
    maxPath.layers[0].texturePath.assign(kTerrainTileMaxTexturePath, 'p');
    const std::vector<u8> maxPathBytes = EncodeTerrainTile(maxPath);
    TT_CHECK(t, !maxPathBytes.empty());
    TerrainTileData maxPathDecoded;
    TT_CHECK(t, DecodeTerrainTile(maxPathBytes, maxPathDecoded, &error));
    TT_CHECK(t, maxPathDecoded == maxPath);
    TerrainTileData tooLongPath = MakeFixtureTile(CellCoord{0, 0});
    tooLongPath.layers[0].texturePath.assign(kTerrainTileMaxTexturePath + 1, 'q');
    TT_CHECK(t, EncodeTerrainTile(tooLongPath).empty());

    // 编码拒绝（非法数值/形状 → 空字节流）。
    {
        TerrainTileData badTile = MakeFixtureTile(CellCoord{0, 0});
        badTile.layerCount = 5;
        TT_CHECK(t, EncodeTerrainTile(badTile).empty());
        badTile = MakeFixtureTile(CellCoord{0, 0});
        badTile.heights[5] = std::numeric_limits<float>::quiet_NaN();
        TT_CHECK(t, EncodeTerrainTile(badTile).empty());
        badTile = MakeFixtureTile(CellCoord{0, 0});
        badTile.tint.g = std::numeric_limits<float>::infinity();
        TT_CHECK(t, EncodeTerrainTile(badTile).empty());
        badTile = MakeFixtureTile(CellCoord{0, 0});
        badTile.layers[0].uvScale = 0.0f;
        TT_CHECK(t, EncodeTerrainTile(badTile).empty());
        badTile = MakeFixtureTile(CellCoord{0, 0});
        badTile.layers[0].uvScale = std::numeric_limits<float>::quiet_NaN();
        TT_CHECK(t, EncodeTerrainTile(badTile).empty());
        badTile = MakeFixtureTile(CellCoord{0, 0});
        badTile.weights[1] = 1u; // 未用层权重非 0
        TT_CHECK(t, EncodeTerrainTile(badTile).empty());
        badTile = MakeFixtureTile(CellCoord{0, 0});
        badTile.layerCount = 2;
        badTile.layers[1].texturePath = "b.png";
        badTile.layers[1].uvScale = 2.0f;
        badTile.weights[0] = 200u;
        badTile.weights[1] = 100u; // 权重和 300 > 255
        TT_CHECK(t, EncodeTerrainTile(badTile).empty());
        badTile = MakeFixtureTile(CellCoord{0, 0});
        badTile.cell.x = kWorldCellCoordLimit + 1;
        TT_CHECK(t, EncodeTerrainTile(badTile).empty());
    }

    // 解码拒载：out 保持原样、error 非空。
    TerrainTileData sentinel = source;
    sentinel.heights[0] += 7.0f;
    const auto expectReject = [&](const std::vector<u8>& bad) {
        TerrainTileData out = sentinel;
        std::string msg;
        const bool ok = DecodeTerrainTile(bad, out, &msg);
        return !ok && !msg.empty() && out == sentinel;
    };
    const auto writeU32 = [](std::vector<u8>& buf, std::size_t offset, u32 value) {
        buf[offset + 0] = static_cast<u8>(value & 0xFFu);
        buf[offset + 1] = static_cast<u8>((value >> 8) & 0xFFu);
        buf[offset + 2] = static_cast<u8>((value >> 16) & 0xFFu);
        buf[offset + 3] = static_cast<u8>((value >> 24) & 0xFFu);
    };

    const std::size_t heightsOffset = kTerrainTileHeaderSize + path.size();
    const std::size_t weightsOffset = heightsOffset + kTerrainTileHeightBytes;
    std::vector<u8> bad;
    TT_CHECK(t, expectReject(bad)); // 空
    bad.assign(bytes.begin(), bytes.begin() + 10);
    TT_CHECK(t, expectReject(bad)); // 头不足
    bad = bytes;
    bad[0] = 3u;
    TT_CHECK(t, expectReject(bad)); // 未知版本 3
    bad = bytes;
    bad[2] = 1u;
    TT_CHECK(t, expectReject(bad)); // flags
    bad = bytes;
    bad[4] = 16u;
    bad[5] = 0u;
    TT_CHECK(t, expectReject(bad)); // grid != 17
    bad = bytes;
    bad[6] = 5u;
    TT_CHECK(t, expectReject(bad)); // layerCount > 4
    bad = bytes;
    bad[7] = 2u;
    TT_CHECK(t, expectReject(bad)); // receiveLight 非 0/1
    bad = bytes;
    writeU32(bad, 8, static_cast<u32>(kWorldCellCoordLimit + 1));
    TT_CHECK(t, expectReject(bad)); // cell 越界
    bad = bytes;
    writeU32(bad, 16, 0x41000000u); // cellSize=8
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    writeU32(bad, 16, 0x7FC00000u); // cellSize=NaN
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    writeU32(bad, 20, 0x7FC00000u); // tint NaN
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    writeU32(bad, 36, static_cast<u32>(kTerrainTileMaxTexturePath + 1));
    TT_CHECK(t, expectReject(bad)); // 路径过长
    bad = bytes;
    writeU32(bad, 40, 0x00000000u); // 已用层 uvScale=0
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    writeU32(bad, 40, 0x7FC00000u); // 已用层 uvScale=NaN
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    writeU32(bad, 44, 1u); // 未用层 textureLen 非 0
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    writeU32(bad, 48, 0x3F800000u); // 未用层 uvScale 非 0 (=1)
    TT_CHECK(t, expectReject(bad));
    bad = bytes;
    writeU32(bad, 36, static_cast<u32>(path.size() + kTerrainTileHeightBytes +
                                       kTerrainTileWeightBytes + 1));
    TT_CHECK(t, expectReject(bad)); // 路径长度越界（总和超过剩余字节）
    bad = bytes;
    bad.resize(bad.size() - 1);
    TT_CHECK(t, expectReject(bad)); // 尾部截断
    bad = bytes;
    bad.push_back(0u);
    TT_CHECK(t, expectReject(bad)); // 尾部多余字节
    bad = bytes;
    writeU32(bad, heightsOffset, 0x7FC00000u);
    TT_CHECK(t, expectReject(bad)); // 高度 NaN
    bad = bytes;
    bad[weightsOffset + 1u] = 1u;
    TT_CHECK(t, expectReject(bad)); // 未用层权重非 0

    // 权重和 > 255 拒载。
    TerrainTileData twoLayers = MakeFixtureTile(CellCoord{0, 0});
    twoLayers.layerCount = 2;
    twoLayers.layers[1].texturePath = "b.png";
    twoLayers.layers[1].uvScale = 2.0f;
    twoLayers.weights.fill(0);
    for (std::size_t v = 0; v < kTerrainTileVertices; ++v) {
        twoLayers.weights[v * 4u + 0u] = 120u;
        twoLayers.weights[v * 4u + 1u] = 130u;
    }
    const std::vector<u8> twoBytes = EncodeTerrainTile(twoLayers);
    TT_CHECK(t, !twoBytes.empty());
    TerrainTileData twoDecoded;
    TT_CHECK(t, DecodeTerrainTile(twoBytes, twoDecoded, &error));
    TT_CHECK(t, twoDecoded == twoLayers);
    const std::size_t twoWeightsOffset =
        kTerrainTileHeaderSize + twoLayers.layers[0].texturePath.size() +
        twoLayers.layers[1].texturePath.size() + kTerrainTileHeightBytes;
    bad = twoBytes;
    bad[twoWeightsOffset + 0u] = 200u;
    bad[twoWeightsOffset + 1u] = 100u;
    TT_CHECK(t, expectReject(bad));
}

// ---- M17.1 v1 旧包只读兼容迁移 ------------------------------------------------------

void TestTerrainV1Compat(TestContext& t) {
    TerrainPatchMaterial material;
    material.texturePath = "textures/terrain/legacy.png";
    material.tint = glm::vec4{0.15f, 0.25f, 0.35f, 0.85f};
    material.receiveLight = false;
    const std::vector<TerrainPatchCell> patches = SplitTerrainFixtureIntoPatches(material);
    TT_CHECK(t, patches.size() == 16);

    std::map<std::pair<int, int>, TerrainTileData> tiles;
    bool metadataOk = true;
    bool weightsOk = true;
    bool reencodeOk = true;
    bool fixtureClose = true;
    for (const TerrainPatchCell& cell : patches) {
        const std::vector<u8> v1Bytes = EncodeTerrainPatch(cell.patch);
        if (v1Bytes.empty()) {
            metadataOk = false;
            continue;
        }
        TerrainTileData tile;
        std::string err;
        if (!DecodeTerrainTile(v1Bytes, tile, &err) || !err.empty()) {
            metadataOk = false;
            continue;
        }
        if (tile.cell != cell.coord || tile.layerCount != 1u ||
            tile.layers[0].texturePath != material.texturePath ||
            !SameFloatBits(tile.layers[0].uvScale, 8.0f) || tile.tint != material.tint ||
            tile.receiveLight != material.receiveLight) {
            metadataOk = false;
        }
        for (std::size_t v = 0; v < kTerrainTileVertices; ++v) {
            if (tile.weights[v * 4u + 0u] != 255u || tile.weights[v * 4u + 1u] != 0u ||
                tile.weights[v * 4u + 2u] != 0u || tile.weights[v * 4u + 3u] != 0u) {
                weightsOk = false;
            }
        }
        const std::vector<u8> v2Bytes = EncodeTerrainTile(tile);
        TerrainTileData round;
        if (v2Bytes.empty() || !DecodeTerrainTile(v2Bytes, round, &err) || !(round == tile)) {
            reencodeOk = false;
        }
        const glm::vec3 origin = CellOrigin(tile.cell);
        for (int row = 0; row < kTerrainTileGrid; ++row) {
            for (int col = 0; col < kTerrainTileGrid; ++col) {
                const std::size_t index =
                    static_cast<std::size_t>(row) * 17u + static_cast<std::size_t>(col);
                const float h = TerrainHeight(origin.x + static_cast<float>(col),
                                              origin.z + static_cast<float>(row));
                if (std::fabs(tile.heights[index] - h) > 0.2f) {
                    fixtureClose = false;
                }
            }
        }
        tiles[{tile.cell.x, tile.cell.y}] = std::move(tile);
    }
    TT_CHECK(t, metadataOk);
    TT_CHECK(t, weightsOk);
    TT_CHECK(t, reencodeOk);
    TT_CHECK(t, fixtureClose);
    TT_CHECK(t, tiles.size() == 16u);

    // 迁移后相邻 tile 共享边界高度逐位一致（按 patch 范围重采样的对齐保证）。
    bool boundaryEqual = true;
    for (const auto& [key, tile] : tiles) {
        const auto rightIt = tiles.find({key.first + 1, key.second});
        if (rightIt != tiles.end()) {
            for (int k = 0; k < kTerrainTileGrid; ++k) {
                if (!SameFloatBits(tile.heights[static_cast<std::size_t>(k) * 17u + 16u],
                                   rightIt->second.heights[static_cast<std::size_t>(k) * 17u])) {
                    boundaryEqual = false;
                }
            }
        }
        const auto upIt = tiles.find({key.first, key.second + 1});
        if (upIt != tiles.end()) {
            for (int k = 0; k < kTerrainTileGrid; ++k) {
                if (!SameFloatBits(tile.heights[16u * 17u + static_cast<std::size_t>(k)],
                                   upIt->second.heights[static_cast<std::size_t>(k)])) {
                    boundaryEqual = false;
                }
            }
        }
    }
    TT_CHECK(t, boundaryEqual);

    // 坏 v1 数据经 DecodeTerrainTile 拒载且 out 不变。
    const std::vector<u8> v1Bytes = EncodeTerrainPatch(patches.front().patch);
    std::vector<u8> bad = v1Bytes;
    bad.push_back(0u);
    TerrainTileData sentinel = tiles.begin()->second;
    sentinel.heights[0] += 3.0f;
    TerrainTileData out = sentinel;
    std::string err;
    TT_CHECK(t, !DecodeTerrainTile(bad, out, &err));
    TT_CHECK(t, !err.empty());
    TT_CHECK(t, out == sentinel);
}

// ---- world_demo 生成工具 ---------------------------------------------------------

void RemoveTempWorld(const std::string& dir) {
    const std::string worldFile = dir + "/world_demo.world";
    (void)FileSystem::RemoveFile(worldFile);
    for (int y = -4; y <= 3; ++y) {
        for (int x = -4; x <= 3; ++x) {
            (void)FileSystem::RemoveFile(dir + "/cells/c_" + std::to_string(x) + "_" +
                                         std::to_string(y) + ".gsc");
        }
    }
    (void)FileSystem::RemoveEmptyDirectory(dir + "/cells");
    (void)FileSystem::RemoveEmptyDirectory(dir);
}

void TestWorldDemoGeneration(TestContext& t) {
    const std::string dir = "terrain_selftest_world";
    RemoveTempWorld(dir); // 清掉异常中断可能残留的旧文件

    WorldGenStats stats;
    std::string error;
    TT_CHECK(t, GenerateWorldDemo("scenes/demo_lighting.scene", dir, &stats, &error));
    TT_CHECK(t, error.empty());
    TT_CHECK(t, stats.cells == 64);
    TT_CHECK(t, stats.terrainCells == 16);
    TT_CHECK(t, stats.entities == 26); // demo_lighting 27 实体 - 1 整幅地形
    TT_CHECK(t, stats.entityCells > 0);
    TT_CHECK(t, stats.packageBytes > 0);

    WorldIndex index;
    TT_CHECK(t, WorldIndex::Load(dir + "/world_demo.world", index, &error));
    TT_CHECK(t, index.CellCount() == 64);
    TT_CHECK(t, index.name == "world_demo");

    std::set<std::pair<int, int>> terrainCells;
    std::set<long long> entityUids;
    int fragmentEntities = 0;
    bool packagesValid = true;
    bool coordsOk = true;
    bool sawCamera = false;
    bool sawTerrainEntityInEntities = false;
    bool terrainV2Valid = true;
    std::vector<std::vector<u8>> firstPassPackages;
    firstPassPackages.reserve(64);

    for (const WorldCellEntry& entry : index.cells) {
        const std::string path = dir + "/" + entry.package;
        const auto bytes = FileSystem::ReadBinary(path);
        if (!bytes.has_value()) {
            packagesValid = false;
            continue;
        }
        firstPassPackages.push_back(*bytes);
        CellPackage package;
        if (!CellPackage::Decode(*bytes, package, &error)) {
            packagesValid = false;
            continue;
        }
        coordsOk = coordsOk && package.coord == entry.coord;
        if (const CellSegment* terrainSegment = package.Find(CellSegmentType::Terrain)) {
            terrainCells.emplace(entry.coord.x, entry.coord.y);
            TerrainTileData tile;
            if (!DecodeTerrainTile(terrainSegment->payload, tile, &error)) {
                terrainV2Valid = false;
            } else {
                if (tile.cell != entry.coord || tile.layerCount != 1u ||
                    !SameFloatBits(tile.layers[0].uvScale, 8.0f)) {
                    terrainV2Valid = false;
                }
                if (EncodeTerrainTile(tile) != terrainSegment->payload) {
                    terrainV2Valid = false;
                }
                const glm::vec3 origin = CellOrigin(entry.coord);
                for (std::size_t index = 0; index < kTerrainTileVertices; ++index) {
                    if (tile.weights[index * 4u + 0u] != 255u ||
                        tile.weights[index * 4u + 1u] != 0u ||
                        tile.weights[index * 4u + 2u] != 0u ||
                        tile.weights[index * 4u + 3u] != 0u) {
                        terrainV2Valid = false;
                    }
                }
                for (int row = 0; row < kTerrainTileGrid; ++row) {
                    for (int col = 0; col < kTerrainTileGrid; ++col) {
                        const std::size_t index = static_cast<std::size_t>(row) * 17u +
                                                  static_cast<std::size_t>(col);
                        const float h = TerrainHeight(
                            origin.x + static_cast<float>(col) * kTerrainVertexPitch,
                            origin.z + static_cast<float>(row) * kTerrainVertexPitch);
                        if (!SameFloatBits(tile.heights[index], h)) {
                            terrainV2Valid = false;
                        }
                    }
                }
            }
            if (entry.coord.x < -2 || entry.coord.x > 1 || entry.coord.y < -2 ||
                entry.coord.y > 1) {
                coordsOk = false;
            }
        }
        if (const CellSegment* entitiesSegment = package.Find(CellSegmentType::Entities)) {
            const std::string text(entitiesSegment->payload.begin(),
                                   entitiesSegment->payload.end());
            const nlohmann::json root = nlohmann::json::parse(text, nullptr, false);
            if (root.is_discarded() || !root.is_object()) {
                packagesValid = false;
                continue;
            }
            const auto entitiesIt = root.find("entities");
            if (entitiesIt == root.end() || !entitiesIt->is_array()) {
                packagesValid = false;
                continue;
            }
            fragmentEntities += static_cast<int>(entitiesIt->size());
            for (const nlohmann::json& item : *entitiesIt) {
                const auto nameIt = item.find("name");
                if (nameIt != item.end() && nameIt->is_string()) {
                    const std::string name = nameIt->get<std::string>();
                    sawCamera = sawCamera || name == "Camera";
                    sawTerrainEntityInEntities = sawTerrainEntityInEntities || name == "Terrain";
                }
                const auto uidIt = item.find("_uid");
                if (uidIt != item.end() && uidIt->is_number_integer()) {
                    entityUids.insert(uidIt->get<long long>());
                }
            }
        }
    }
    TT_CHECK(t, packagesValid);
    TT_CHECK(t, coordsOk);
    TT_CHECK(t, terrainV2Valid);
    TT_CHECK(t, terrainCells.size() == 16);
    TT_CHECK(t, fragmentEntities == 26);
    TT_CHECK(t, entityUids.size() == 26);
    TT_CHECK(t, sawCamera);
    TT_CHECK(t, !sawTerrainEntityInEntities);

    // 确定性：再生成一次，清单与全部 64 包逐字节一致。
    const auto worldTextFirst = FileSystem::ReadText(dir + "/world_demo.world");
    WorldGenStats secondStats;
    TT_CHECK(t, GenerateWorldDemo("scenes/demo_lighting.scene", dir, &secondStats, &error));
    TT_CHECK(t, secondStats.cells == stats.cells && secondStats.packageBytes == stats.packageBytes);
    const auto worldTextSecond = FileSystem::ReadText(dir + "/world_demo.world");
    TT_CHECK(t, worldTextFirst.has_value() && worldTextSecond.has_value() &&
                   *worldTextFirst == *worldTextSecond);
    bool deterministic = true;
    usize secondIndex = 0;
    for (const WorldCellEntry& entry : index.cells) {
        const auto bytes = FileSystem::ReadBinary(dir + "/" + entry.package);
        if (!bytes.has_value() || secondIndex >= firstPassPackages.size() ||
            *bytes != firstPassPackages[secondIndex]) {
            deterministic = false;
        }
        ++secondIndex;
    }
    TT_CHECK(t, deterministic);

    // 坏源场景：不存在路径 → 失败且写 error。
    TT_CHECK(t, !GenerateWorldDemo("scenes/__no_such_scene__.scene", dir, nullptr, &error));
    TT_CHECK(t, !error.empty());

    RemoveTempWorld(dir);
    TT_CHECK(t, !FileSystem::Exists(dir));
}

// ---- M17.2 地形 LOD：网格公式 / 逐位一致 / skirt / 选级 --------------------------

bool SameVertexExact(const MeshVertex& a, const MeshVertex& b) {
    return SameFloatBits(a.position.x, b.position.x) &&
           SameFloatBits(a.position.y, b.position.y) &&
           SameFloatBits(a.position.z, b.position.z) &&
           SameFloatBits(a.normal.x, b.normal.x) &&
           SameFloatBits(a.normal.y, b.normal.y) &&
           SameFloatBits(a.normal.z, b.normal.z) &&
           SameFloatBits(a.uv.x, b.uv.x) && SameFloatBits(a.uv.y, b.uv.y);
}

TerrainTileData MakeHeightFunctionTile(const CellCoord& coord, float offset) {
    TerrainTileData tile;
    tile.cell = coord;
    tile.layerCount = 1;
    tile.layers[0].texturePath = "textures/terrain/lod.png";
    tile.layers[0].uvScale = 8.0f;
    const glm::vec3 origin = CellOrigin(coord);
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const float x = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
            const float z = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
            const float h = offset + 2.0f * std::sin(3.14159265f * x / 8.0f) +
                            1.5f * std::sin(3.14159265f * z / 8.0f);
            const std::size_t index =
                static_cast<std::size_t>(row) * static_cast<std::size_t>(kTerrainTileGrid) +
                static_cast<std::size_t>(col);
            tile.heights[index] = h;
            tile.weights[index * 4u] = 255;
        }
    }
    return tile;
}

void TestTerrainLod(TestContext& t) {
    // 1) 顶点/索引公式（含 skirt：底部每侧 n 个顶点，顶部复用基础边界；索引 24(n-1)）。
    const int expectedStride[3] = {1, 2, 4};
    const int expectedGrid[3] = {17, 9, 5};
    const std::size_t expectedBaseV[3] = {289u, 81u, 25u};
    const std::size_t expectedBaseI[3] = {1536u, 384u, 96u};
    const std::size_t expectedTotalV[3] = {357u, 117u, 45u};
    const std::size_t expectedTotalI[3] = {1920u, 576u, 192u};
    for (int lod = 0; lod < kTerrainLodLevelCount; ++lod) {
        TT_CHECK(t, TerrainLodStride(lod) == expectedStride[lod]);
        TT_CHECK(t, TerrainLodGridSize(lod) == expectedGrid[lod]);
        TT_CHECK(t, TerrainLodBaseVertexCount(lod) == expectedBaseV[lod]);
        TT_CHECK(t, TerrainLodBaseIndexCount(lod) == expectedBaseI[lod]);
        TT_CHECK(t, TerrainLodBaseVertexCount(lod) + TerrainLodSkirtVertexCount(lod, true) ==
                       expectedTotalV[lod]);
        TT_CHECK(t, TerrainLodBaseIndexCount(lod) + TerrainLodSkirtIndexCount(lod, true) ==
                       expectedTotalI[lod]);
    }

    // 2) LOD0 基础网格与 MakeTerrainTileMeshData 逐位一致；skirt 仅追加在后段。
    const TerrainTileData fixture = MakeFixtureTile(CellCoord{0, 0});
    const MeshData legacy = MakeTerrainTileMeshData(fixture);
    TT_CHECK(t, legacy.vertices.size() == kTerrainTileVertices);
    {
        TerrainMeshOptions opts;
        opts.lodLevel = 0;
        opts.includeSkirt = false;
        const MeshData noSkirt = BuildTerrainMesh(fixture, opts);
        TT_CHECK(t, noSkirt.vertices.size() == legacy.vertices.size());
        TT_CHECK(t, noSkirt.indices == legacy.indices);
        bool exact = noSkirt.vertices.size() == legacy.vertices.size();
        for (std::size_t i = 0; exact && i < legacy.vertices.size(); ++i) {
            exact = exact && SameVertexExact(noSkirt.vertices[i], legacy.vertices[i]);
        }
        TT_CHECK(t, exact);

        opts.includeSkirt = true;
        opts.skirtDepth = 1.0f;
        const MeshData withSkirt = BuildTerrainMesh(fixture, opts);
        TT_CHECK(t, withSkirt.vertices.size() == kTerrainTileVertices + 4u * 17u);
        TT_CHECK(t, withSkirt.indices.size() == legacy.indices.size() + 24u * 16u);
        bool prefixExact = true;
        for (std::size_t i = 0; i < legacy.vertices.size(); ++i) {
            prefixExact = prefixExact && SameVertexExact(withSkirt.vertices[i], legacy.vertices[i]);
        }
        TT_CHECK(t, prefixExact);
        TT_CHECK(t, std::equal(legacy.indices.begin(), legacy.indices.end(),
                               withSkirt.indices.begin()));

        // R2 验收修复：裙边底顶点法线继承上边缘表面法线（不再水平向外），
        // 双面光照下背面裙边与表面明暗一致，消除"高光亮条"。
        const int n0 = TerrainLodGridSize(0);
        bool skirtNormalsInherited = true;
        for (int side = 0; side < 4; ++side) {
            for (int i = 0; i < n0; ++i) {
                u32 topIndex = 0;
                switch (side) {
                case 0: topIndex = static_cast<u32>(i); break;
                case 1: topIndex = static_cast<u32>((n0 - 1) * n0 + i); break;
                case 2: topIndex = static_cast<u32>(i * n0); break;
                default: topIndex = static_cast<u32>(i * n0 + (n0 - 1)); break;
                }
                const MeshVertex& bottomV = withSkirt.vertices[kTerrainTileVertices +
                    static_cast<std::size_t>(side) * static_cast<std::size_t>(n0) + i];
                const MeshVertex& topV = withSkirt.vertices[topIndex];
                skirtNormalsInherited =
                    skirtNormalsInherited && bottomV.position.y < topV.position.y - 0.5f &&
                    glm::all(glm::epsilonEqual(bottomV.normal, -topV.normal, 1.0e-6f));
            }
        }
        TT_CHECK(t, skirtNormalsInherited);
    }

    // 3) LOD1/2 抽稀顶点位置/UV/法线 + 平铺高度法线 + 线性坡法线。
    TerrainTileData flat = MakeFixtureTile(CellCoord{0, 0});
    flat.heights.fill(3.0f);
    for (int lod = 1; lod < kTerrainLodLevelCount; ++lod) {
        const int stride = TerrainLodStride(lod);
        const int n = TerrainLodGridSize(lod);
        const glm::vec3 origin = CellOrigin(fixture.cell);
        TerrainMeshOptions opts;
        opts.lodLevel = lod;
        opts.includeSkirt = false;
        const MeshData mesh = BuildTerrainMesh(fixture, opts);
        TT_CHECK(t, mesh.vertices.size() == static_cast<std::size_t>(n) * static_cast<std::size_t>(n));
        TT_CHECK(t, mesh.indices.size() == static_cast<std::size_t>(n - 1) *
                                                   static_cast<std::size_t>(n - 1) * 6u);
        bool positionsOk = true;
        bool uvOk = true;
        bool normalOk = true;
        bool indicesOk = true;
        for (u32 index : mesh.indices) {
            indicesOk = indicesOk && index < mesh.vertices.size();
        }
        for (int row = 0; row < n; ++row) {
            for (int col = 0; col < n; ++col) {
                const MeshVertex& v =
                    mesh.vertices[static_cast<std::size_t>(row) * static_cast<std::size_t>(n) +
                                  static_cast<std::size_t>(col)];
                const int gc = col * stride;
                const int gr = row * stride;
                const float expectedH = fixture.heights[static_cast<std::size_t>(gr) * 17u +
                                                        static_cast<std::size_t>(gc)];
                positionsOk = positionsOk &&
                              v.position.x == origin.x + static_cast<float>(gc) * kTerrainVertexPitch &&
                              v.position.y == expectedH &&
                              v.position.z == origin.z + static_cast<float>(gr) * kTerrainVertexPitch;
                uvOk = uvOk && v.uv.x == static_cast<float>(gc) / 16.0f &&
                       v.uv.y == static_cast<float>(gr) / 16.0f;
                const float len = glm::length(v.normal);
                normalOk = normalOk && std::fabs(len - 1.0f) < 1.0e-4f;
            }
        }
        TT_CHECK(t, positionsOk);
        TT_CHECK(t, uvOk);
        TT_CHECK(t, normalOk);
        TT_CHECK(t, indicesOk);

        const MeshData flatMesh = BuildTerrainMesh(flat, opts);
        bool flatNormalOk = flatMesh.vertices.size() == mesh.vertices.size();
        for (std::size_t i = 0; flatNormalOk && i < flatMesh.vertices.size(); ++i) {
            flatNormalOk = EqualVec3Exact(flatMesh.vertices[i].normal, glm::vec3{0.0f, 1.0f, 0.0f});
        }
        TT_CHECK(t, flatNormalOk);

        // 线性高度场 h = 2*col + 3*row（tile 局部坐标，受原点平移影响）：法线恒定。
        TerrainTileData linear = flat;
        for (int row = 0; row < kTerrainTileGrid; ++row) {
            for (int col = 0; col < kTerrainTileGrid; ++col) {
                linear.heights[static_cast<std::size_t>(row) * 17u +
                               static_cast<std::size_t>(col)] =
                    static_cast<float>(2 * col + 3 * row);
            }
        }
        const MeshData linearMesh = BuildTerrainMesh(linear, opts);
        const glm::vec3 expectedNormal = glm::normalize(glm::vec3{-2.0f, 1.0f, -3.0f});
        bool linearNormalOk = linearMesh.vertices.size() == mesh.vertices.size();
        for (std::size_t i = 0; linearNormalOk && i < linearMesh.vertices.size(); ++i) {
            const glm::vec3 n = linearMesh.vertices[i].normal;
            linearNormalOk = glm::length(n - expectedNormal) < 1.0e-4f;
        }
        TT_CHECK(t, linearNormalOk);
    }

    // 4) skirt：每侧 n 个底部顶点（top 复用 base 边界）、位置/法线/UV/绕序。
    const float skirtDepth = 2.5f;
    const glm::vec2 tileCenter{
        CellOrigin(fixture.cell).x + 0.5f * static_cast<float>(kTerrainCellQuads) *
                                          kTerrainVertexPitch,
        CellOrigin(fixture.cell).z + 0.5f * static_cast<float>(kTerrainCellQuads) *
                                          kTerrainVertexPitch};
    for (int lod = 0; lod < kTerrainLodLevelCount; ++lod) {
        const int n = TerrainLodGridSize(lod);
        const std::size_t baseV = TerrainLodBaseVertexCount(lod);
        const std::size_t baseI = TerrainLodBaseIndexCount(lod);
        TerrainMeshOptions opts;
        opts.lodLevel = lod;
        opts.includeSkirt = true;
        opts.skirtDepth = skirtDepth;
        const MeshData mesh = BuildTerrainMesh(fixture, opts);
        TT_CHECK(t, mesh.vertices.size() == baseV + 4u * static_cast<std::size_t>(n));
        TT_CHECK(t, mesh.indices.size() == baseI + 24u * static_cast<std::size_t>(n - 1));
        TT_CHECK(t, mesh.vertices.size() == TerrainLodBaseVertexCount(lod) +
                                               TerrainLodSkirtVertexCount(lod, true));
        bool baseIndicesOk = mesh.indices.size() >= baseI;
        for (std::size_t i = 0; baseIndicesOk && i < baseI; ++i) {
            baseIndicesOk = mesh.indices[i] < baseV;
        }
        TT_CHECK(t, baseIndicesOk);
        bool bottomsOk = true;
        for (int side = 0; side < 4; ++side) {
            for (int i = 0; i < n; ++i) {
                const std::size_t topIndex =
                    side == 0   ? static_cast<std::size_t>(i)
                    : side == 1 ? static_cast<std::size_t>((n - 1) * n + i)
                    : side == 2 ? static_cast<std::size_t>(i * n)
                                : static_cast<std::size_t>(i * n + (n - 1));
                const MeshVertex& top = mesh.vertices[topIndex];
                const MeshVertex& bottom =
                    mesh.vertices[baseV + static_cast<std::size_t>(side * n + i)];
                // R2 验收修复：裙边法线继承上边缘表面法线（不再水平向外），
                // 双面光照下背面裙边与表面明暗一致。
                bottomsOk = bottomsOk && bottom.position.x == top.position.x &&
                            bottom.position.z == top.position.z &&
                            bottom.position.y == top.position.y - skirtDepth &&
                            EqualVec2Exact(bottom.uv, top.uv) &&
                            EqualVec3Exact(bottom.normal, -top.normal);
            }
        }
        TT_CHECK(t, bottomsOk);
        bool windingOk = true;
        for (std::size_t i = baseI; i + 2 < mesh.indices.size(); i += 3) {
            const MeshVertex& a = mesh.vertices[mesh.indices[i]];
            const MeshVertex& b = mesh.vertices[mesh.indices[i + 1]];
            const MeshVertex& c = mesh.vertices[mesh.indices[i + 2]];
            const glm::vec3 faceNormal = glm::cross(b.position - a.position, c.position - a.position);
            glm::vec3 outward{0.0f, 0.0f, 0.0f};
            if (mesh.indices[i] >= baseV || mesh.indices[i + 1] >= baseV ||
                mesh.indices[i + 2] >= baseV) {
                // 裙边三角形的法线是表面法线（不再朝外），改用几何外向：质心相对 tile 中心的 XZ 方向。
                const glm::vec3 centroid = (a.position + b.position + c.position) / 3.0f;
                const glm::vec2 fromCenter = glm::vec2{centroid.x, centroid.z} - tileCenter;
                const float len = glm::length(fromCenter);
                outward = len > 1.0e-6f ? glm::vec3{fromCenter.x / len, 0.0f, fromCenter.y / len}
                                        : glm::vec3{0.0f, 1.0f, 0.0f};
            }
            // R2 第三轮：裙边绕序改朝内（从地形内部看为正面），面法线与几何外向相反。
            windingOk = windingOk && glm::dot(faceNormal, outward) < 0.0f;
        }
        TT_CHECK(t, windingOk);
    }

    // 裙边按边掩码裁剪：仅处理置位边，掩码 0 等价无 skirt。
    {
        TerrainMeshOptions opts;
        opts.lodLevel = 1;
        opts.includeSkirt = true;
        opts.skirtSides = 0x5u; // side0(−Z) + side2(−X)
        opts.skirtDepth = 1.0f;
        const MeshData partial = BuildTerrainMesh(fixture, opts);
        const int n = TerrainLodGridSize(1);
        TT_CHECK(t, partial.vertices.size() ==
                           TerrainLodBaseVertexCount(1) + 2u * static_cast<std::size_t>(n));
        TT_CHECK(t, partial.indices.size() ==
                           TerrainLodBaseIndexCount(1) + 2u * 6u * static_cast<std::size_t>(n - 1));
        TT_CHECK(t, EqualVec3Exact(partial.vertices[TerrainLodBaseVertexCount(1)].normal,
                                   -partial.vertices[0].normal));
        TT_CHECK(t, EqualVec3Exact(partial.vertices[TerrainLodBaseVertexCount(1) +
                                                         static_cast<std::size_t>(n)]
                                       .normal,
                                   -partial.vertices[0].normal));
        opts.skirtSides = 0u;
        const MeshData none = BuildTerrainMesh(fixture, opts);
        TT_CHECK(t, none.vertices.size() == TerrainLodBaseVertexCount(1));
        TT_CHECK(t, none.indices.size() == TerrainLodBaseIndexCount(1));
    }

    // 裙边深度规范化：负值按 0，NaN 回退默认 pitch，有限正值原样。
    {
        TerrainMeshOptions opts;
        opts.lodLevel = 0;
        opts.includeSkirt = true;
        opts.skirtDepth = -4.0f;
        const MeshData clamped = BuildTerrainMesh(flat, opts);
        const MeshVertex& top = clamped.vertices[0];
        const MeshVertex& bottom = clamped.vertices[TerrainLodBaseVertexCount(0)];
        TT_CHECK(t, bottom.position.y == top.position.y);
        opts.skirtDepth = std::numeric_limits<float>::quiet_NaN();
        const MeshData fallback = BuildTerrainMesh(flat, opts);
        TT_CHECK(t, fallback.vertices[TerrainLodBaseVertexCount(0)].position.y ==
                       top.position.y - kTerrainVertexPitch);
    }

    // 5) 相邻异级 tile（A=LOD1, B=LOD2）边界 skirt 存在且可配深度覆盖采样高差。
    {
        const TerrainTileData tileA = MakeHeightFunctionTile(CellCoord{0, 0}, 0.0f);
        const TerrainTileData tileB = MakeHeightFunctionTile(CellCoord{1, 0}, 0.0f);
        auto boundaryHeight = [](const TerrainTileData& tile, int col, float worldZ) -> float {
            const float gz = worldZ / kTerrainVertexPitch;
            const int r0 = std::clamp(static_cast<int>(std::floor(gz)), 0, kTerrainCellQuads - 1);
            const float tz = std::clamp(gz - static_cast<float>(r0), 0.0f, 1.0f);
            const float h0 = tile.heights[static_cast<std::size_t>(r0) * 17u +
                                          static_cast<std::size_t>(col)];
            const float h1 = tile.heights[static_cast<std::size_t>(r0 + 1) * 17u +
                                          static_cast<std::size_t>(col)];
            return h0 + (h1 - h0) * tz;
        };
        auto coarseBoundaryHeight = [&boundaryHeight](const TerrainTileData& tile, int stride,
                                                      float worldZ) -> float {
            const float step = static_cast<float>(stride);
            const float gz = worldZ / step;
            const int s0 = std::clamp(static_cast<int>(std::floor(gz)), 0, 16 / stride - 1);
            const float tz = std::clamp(gz - static_cast<float>(s0), 0.0f, 1.0f);
            const float z0 = static_cast<float>(s0) * step;
            const float z1 = static_cast<float>(s0 + 1) * step;
            return boundaryHeight(tile, 16, z0) +
                   (boundaryHeight(tile, 16, z1) - boundaryHeight(tile, 16, z0)) * tz;
        };
        // 同一世界边界的双线性规则不等价于不同步长的采样线性插值：用原始 grid 值计算最规范的
        // 异级边界差（LOD1: 2m 步长；LOD2: 4m 步长；x=16 边界）。
        float maxDiff = 0.0f;
        for (int step = 0; step <= 64; ++step) {
            const float z = static_cast<float>(step) * 0.25f;
            const float a = coarseBoundaryHeight(tileA, 2, z);
            // tileB 的 col0 高度在相同 world z 下与 tileA col16 近似一致（同一世界函数）。
            // 用 tileB 的 col0 高度场构造 LOD2 边界插值。
            const float gz4 = z / 4.0f;
            const int s0 = std::clamp(static_cast<int>(std::floor(gz4)), 0, 3);
            const float tz = std::clamp(gz4 - static_cast<float>(s0), 0.0f, 1.0f);
            const float z0 = static_cast<float>(s0) * 4.0f;
            const float z1 = static_cast<float>(s0 + 1) * 4.0f;
            const float hb0 = boundaryHeight(tileB, 0, z0);
            const float hb1 = boundaryHeight(tileB, 0, z1);
            const float b = hb0 + (hb1 - hb0) * tz;
            maxDiff = std::max(maxDiff, std::fabs(a - b));
        }
        TT_CHECK(t, maxDiff > 0.1f); // 异级边界确实存在采样高差（skirt 有存在意义）
        const float coverDepth = maxDiff + 0.5f;
        TerrainMeshOptions optsA;
        optsA.lodLevel = 1;
        optsA.includeSkirt = true;
        optsA.skirtDepth = coverDepth;
        TerrainMeshOptions optsB;
        optsB.lodLevel = 2;
        optsB.includeSkirt = true;
        optsB.skirtDepth = coverDepth;
        const MeshData meshA = BuildTerrainMesh(tileA, optsA);
        const MeshData meshB = BuildTerrainMesh(tileB, optsB);
        const int nA = TerrainLodGridSize(1);
        const int nB = TerrainLodGridSize(2);
        bool aEdgeSkirt = meshA.vertices.size() ==
                          TerrainLodBaseVertexCount(1) + TerrainLodSkirtVertexCount(1, true);
        const std::size_t aBaseV = TerrainLodBaseVertexCount(1);
        for (int i = 0; i < nA; ++i) {
            const std::size_t topIndex = static_cast<std::size_t>(i * nA + (nA - 1));
            const MeshVertex& top = meshA.vertices[topIndex];
            const MeshVertex& bottom =
                meshA.vertices[aBaseV + static_cast<std::size_t>(3 * nA + i)];
            aEdgeSkirt = aEdgeSkirt && bottom.position.x == top.position.x &&
                         bottom.position.y == top.position.y - coverDepth &&
                         bottom.normal == -top.normal;
        }
        TT_CHECK(t, aEdgeSkirt);
        bool bEdgeSkirt = meshB.vertices.size() ==
                          TerrainLodBaseVertexCount(2) + TerrainLodSkirtVertexCount(2, true);
        const std::size_t bBaseV = TerrainLodBaseVertexCount(2);
        for (int i = 0; i < nB; ++i) {
            const std::size_t topIndex = static_cast<std::size_t>(i * nB);
            const MeshVertex& top = meshB.vertices[topIndex];
            const MeshVertex& bottom =
                meshB.vertices[bBaseV + static_cast<std::size_t>(2 * nB + i)];
            bEdgeSkirt = bEdgeSkirt && bottom.position.x == top.position.x &&
                         bottom.position.y == top.position.y - coverDepth &&
                         bottom.normal == -top.normal;
        }
        TT_CHECK(t, bEdgeSkirt);
        TT_CHECK(t, maxDiff <= coverDepth);
    }

    // 5b) 人工崖壁用例：相邻 tile 高差 5 m，默认 skirt 1 m 封不住，配置 skirtDepth=5 m 覆盖。
    {
        TerrainTileData low = MakeFixtureTile(CellCoord{0, 0});
        low.heights.fill(0.0f);
        TerrainTileData high = MakeFixtureTile(CellCoord{1, 0});
        high.heights.fill(5.0f);
        TerrainMeshOptions defaultOpts;
        defaultOpts.lodLevel = 0;
        defaultOpts.includeSkirt = true;
        const MeshData lowMeshDefault = BuildTerrainMesh(low, defaultOpts);
        const MeshData highMeshDefault = BuildTerrainMesh(high, defaultOpts);
        const float lowTop = 0.0f;
        const float highTop = 5.0f;
        const float defaultLowBottom = lowMeshDefault.vertices[kTerrainTileVertices].position.y;
        const float defaultHighBottom = highMeshDefault.vertices[kTerrainTileVertices].position.y;
        TT_CHECK(t, std::fabs(defaultLowBottom - (lowTop - kTerrainVertexPitch)) < 1.0e-6f);
        TT_CHECK(t, std::fabs(defaultHighBottom - (highTop - kTerrainVertexPitch)) < 1.0e-6f);
        TT_CHECK(t, highTop - lowTop > kTerrainVertexPitch); // 默认深度不足（封不住人工崖壁）
        TerrainMeshOptions cliffOpts;
        cliffOpts.lodLevel = 0;
        cliffOpts.includeSkirt = true;
        cliffOpts.skirtDepth = 5.0f;
        const MeshData lowMesh = BuildTerrainMesh(low, cliffOpts);
        const MeshData highMesh = BuildTerrainMesh(high, cliffOpts);
        const float lowBottom = lowMesh.vertices[kTerrainTileVertices].position.y;
        const float highBottom = highMesh.vertices[kTerrainTileVertices].position.y;
        TT_CHECK(t, std::fabs(lowBottom - (lowTop - 5.0f)) < 1.0e-6f);
        TT_CHECK(t, std::fabs(highBottom - (highTop - 5.0f)) < 1.0e-6f);
        // 高 tile 的 skirt 下沿降到低 tile 顶面，低 tile 的 skirt 继续向下：覆盖连续。
        TT_CHECK(t, highBottom <= lowTop && lowBottom < highBottom);
    }

    // 6) chunk 2×2 分组（floorDiv 负 cell）、组级 min-ring 选级、阈值/强制 LOD0。
    TT_CHECK(t, TerrainFloorDiv2(0) == 0 && TerrainFloorDiv2(1) == 0 &&
                   TerrainFloorDiv2(2) == 1 && TerrainFloorDiv2(-1) == -1 &&
                   TerrainFloorDiv2(-2) == -1 && TerrainFloorDiv2(-3) == -2 &&
                   TerrainFloorDiv2(-4) == -2);
    TT_CHECK(t, TerrainChunkOf(CellCoord{0, 0}) == (TerrainChunkCoord{0, 0}));
    TT_CHECK(t, TerrainChunkOf(CellCoord{1, 1}) == (TerrainChunkCoord{0, 0}));
    TT_CHECK(t, TerrainChunkOf(CellCoord{-1, -1}) == (TerrainChunkCoord{-1, -1}));
    TT_CHECK(t, TerrainChunkOf(CellCoord{-2, -2}) == (TerrainChunkCoord{-1, -1}));
    TT_CHECK(t, TerrainChunkOf(CellCoord{2, 3}) == (TerrainChunkCoord{1, 1}));
    TT_CHECK(t, TerrainChunkMinCell(TerrainChunkCoord{-1, 0}) == (CellCoord{-2, 0}));

    TerrainLodConfig cfg; // 默认 lod0MaxRing=1 lod1MaxRing=3
    TT_CHECK(t, cfg.lod0MaxRing == 1 && cfg.lod1MaxRing == 3 && !cfg.forceLod0);
    {
        const TerrainLodConfig unchanged = SanitizeTerrainLodConfig(cfg);
        TT_CHECK(t, unchanged.lod0MaxRing == 1 && unchanged.lod1MaxRing == 3 &&
                       unchanged.skirtDepth == kTerrainVertexPitch && unchanged.includeSkirt &&
                       !unchanged.forceLod0 && unchanged.maxUploadsPerFrame == 2);
    }
    const CellCoord anchor00{0, 0};
    TT_CHECK(t, TerrainChunkMinRing(TerrainChunkCoord{0, 0}, anchor00) == 0);
    TT_CHECK(t, TerrainChunkMinRing(TerrainChunkCoord{-1, -1}, anchor00) == 1);
    TT_CHECK(t, TerrainChunkMinRing(TerrainChunkCoord{1, 0}, anchor00) == 2);
    TT_CHECK(t, TerrainChunkMinRing(TerrainChunkCoord{2, 2}, anchor00) == 4);
    TT_CHECK(t, TerrainLodForCell(CellCoord{0, 0}, anchor00, cfg) == 0);
    TT_CHECK(t, TerrainLodForCell(CellCoord{1, 1}, anchor00, cfg) == 0);
    TT_CHECK(t, TerrainLodForCell(CellCoord{-1, -1}, anchor00, cfg) == 0);
    TT_CHECK(t, TerrainLodForCell(CellCoord{2, 0}, anchor00, cfg) == 1);
    TT_CHECK(t, TerrainLodForCell(CellCoord{4, 4}, anchor00, cfg) == 2);
    TT_CHECK(t, TerrainLodForCamera(CellCoord{2, 0}, glm::vec3{0.0f, 100.0f, 0.0f}, cfg) == 1);

    const CellCoord anchorNeg{-1, -1};
    TT_CHECK(t, TerrainLodForCell(CellCoord{-1, -1}, anchorNeg, cfg) == 0);
    TT_CHECK(t, TerrainLodForCell(CellCoord{-2, -2}, anchorNeg, cfg) == 0);
    TT_CHECK(t, TerrainLodForCell(CellCoord{0, 0}, anchorNeg, cfg) == 0);
    TT_CHECK(t, TerrainLodForCell(CellCoord{2, 0}, anchorNeg, cfg) == 1);
    TT_CHECK(t, TerrainLodForCell(CellCoord{4, 4}, anchorNeg, cfg) == 2);

    TerrainLodConfig narrow;
    narrow.lod0MaxRing = 0;
    narrow.lod1MaxRing = 1;
    TT_CHECK(t, TerrainLodForCell(CellCoord{0, 0}, anchor00, narrow) == 0);
    TT_CHECK(t, TerrainLodForCell(CellCoord{-1, -1}, anchor00, narrow) == 1);
    TT_CHECK(t, TerrainLodForCell(CellCoord{2, 0}, anchor00, narrow) == 2);
    TerrainLodConfig forced = narrow;
    forced.forceLod0 = true;
    TT_CHECK(t, TerrainLodForCell(CellCoord{4, 4}, anchor00, forced) == 0);
    TerrainLodConfig sanitized = SanitizeTerrainLodConfig(
        TerrainLodConfig{-3, -5, std::numeric_limits<float>::quiet_NaN(), true, false, 0});
    TT_CHECK(t, sanitized.lod0MaxRing == 0 && sanitized.lod1MaxRing == 0);
    TT_CHECK(t, sanitized.skirtDepth == kTerrainVertexPitch);
    TT_CHECK(t, sanitized.maxUploadsPerFrame == 1);

    // 7) LOD1/2 验收场景口径（world_demo terrain 16 tiles，锚点 cell(1,1)）：
    //    4 LOD0 + 12 LOD1；ring tile 数 {0:1,1:3,2:5,3:7}；顶点相对全 LOD0 下降 ≥50%。
    {
        const CellCoord cornerAnchor{1, 1};
        int lodCount[3] = {0, 0, 0};
        std::map<int, int> ringTiles;
        std::size_t baseV = 0;
        std::size_t withSkirtV = 0;
        for (int y = -2; y <= 1; ++y) {
            for (int x = -2; x <= 1; ++x) {
                const CellCoord cell{x, y};
                const int lod = TerrainLodForCell(cell, cornerAnchor, cfg);
                TT_CHECK(t, lod >= 0 && lod < 3);
                ++lodCount[lod];
                ++ringTiles[CellRingDistance(cell, cornerAnchor)];
                baseV += TerrainLodBaseVertexCount(lod);
                withSkirtV += TerrainLodBaseVertexCount(lod) + TerrainLodSkirtVertexCount(lod, true);
            }
        }
        TT_CHECK(t, lodCount[0] == 4 && lodCount[1] == 12 && lodCount[2] == 0);
        TT_CHECK(t, ringTiles.size() == 4 && ringTiles[0] == 1 && ringTiles[1] == 3 &&
                       ringTiles[2] == 5 && ringTiles[3] == 7);
        const std::size_t allLod0Base = 16u * TerrainLodBaseVertexCount(0);
        const std::size_t allLod0Skirt =
            16u * (TerrainLodBaseVertexCount(0) + TerrainLodSkirtVertexCount(0, true));
        TT_CHECK(t, baseV == 4u * 289u + 12u * 81u);
        TT_CHECK(t, withSkirtV == 4u * 357u + 12u * 117u);
        TT_CHECK(t, withSkirtV == 2832u);
        TT_CHECK(t, baseV * 2u <= allLod0Base);
        TT_CHECK(t, withSkirtV * 2u <= allLod0Skirt);
        // 强制 LOD0 后 16 tiles 全 LOD0（含 skirt 5712 顶点）。
        TerrainLodConfig forceAll = cfg;
        forceAll.forceLod0 = true;
        std::size_t forcedV = 0;
        for (int y = -2; y <= 1; ++y) {
            for (int x = -2; x <= 1; ++x) {
                TT_CHECK(t, TerrainLodForCell(CellCoord{x, y}, cornerAnchor, forceAll) == 0);
                forcedV += TerrainLodBaseVertexCount(0) + TerrainLodSkirtVertexCount(0, true);
            }
        }
        TT_CHECK(t, forcedV == allLod0Skirt && forcedV == 5712u);
        std::printf(
            "[TerrainSelfTest] LOD corner anchor(1,1): LOD0=%d LOD1=%d LOD2=%d | ring "
            "0:%d 1:%d 2:%d 3:%d | verts base %zu→%zu (-%.1f%%) withSkirt %zu→%zu (-%.1f%%)\n",
            lodCount[0], lodCount[1], lodCount[2], ringTiles[0], ringTiles[1], ringTiles[2],
            ringTiles[3], allLod0Base, baseV,
            100.0 * static_cast<double>(allLod0Base - baseV) / static_cast<double>(allLod0Base),
            allLod0Skirt, withSkirtV,
            100.0 * static_cast<double>(allLod0Skirt - withSkirtV) /
                static_cast<double>(allLod0Skirt));
    }
}


// ---- M17.3 地形笔刷数学（falloff / 四笔刷 / FlattenTo）----

void TestTerrainBrushMath(TestContext& t) {
    // falloff 边界与单调性
    TT_CHECK(t, SameFloatBits(TerrainBrushFalloff(0.0f, 4.0f), 1.0f));
    TT_CHECK(t, SameFloatBits(TerrainBrushFalloff(4.0f, 4.0f), 0.0f));
    TT_CHECK(t, SameFloatBits(TerrainBrushFalloff(5.0f, 4.0f), 0.0f));
    TT_CHECK(t, SameFloatBits(TerrainBrushFalloff(1.0f, 0.0f), 0.0f));
    TT_CHECK(t, SameFloatBits(TerrainBrushFalloff(1.0f, -1.0f), 0.0f));
    TT_CHECK(t, SameFloatBits(
                    TerrainBrushFalloff(std::numeric_limits<float>::quiet_NaN(), 4.0f), 0.0f));
    TT_CHECK(t, SameFloatBits(
                    TerrainBrushFalloff(1.0f, std::numeric_limits<float>::quiet_NaN()), 0.0f));
    TT_CHECK(t, std::abs(TerrainBrushFalloff(2.0f, 4.0f) - 0.5f) < 1.0e-6f);
    TT_CHECK(t, TerrainBrushFalloff(1.0f, 4.0f) > TerrainBrushFalloff(2.0f, 4.0f));
    TT_CHECK(t, TerrainBrushFalloff(2.0f, 4.0f) > TerrainBrushFalloff(3.0f, 4.0f));

    // 单顶点步进公式
    TT_CHECK(t, SameFloatBits(
                    ApplyTerrainBrushToHeight(BrushType::Raise, 1.0f, 0.0f, 0.5f, 2.0f, 0.5f, 0.0f),
                    1.5f));
    TT_CHECK(t, SameFloatBits(
                    ApplyTerrainBrushToHeight(BrushType::Lower, 1.0f, 0.0f, 0.5f, 2.0f, 0.5f, 0.0f),
                    0.5f));
    TT_CHECK(t, SameFloatBits(
                    ApplyTerrainBrushToHeight(BrushType::Smooth, 0.0f, 1.0f, 1.0f, 2.0f, 0.5f, 0.0f),
                    1.0f));
    TT_CHECK(t, SameFloatBits(
                    ApplyTerrainBrushToHeight(BrushType::Flatten, 0.0f, 0.0f, 0.5f, 1.0f, 0.5f,
                                              4.0f),
                    1.0f));
    TT_CHECK(t, SameFloatBits(
                    ApplyTerrainBrushToHeight(BrushType::Raise, 3.0f, 0.0f, 0.0f, 2.0f, 0.5f, 0.0f),
                    3.0f));
    TT_CHECK(t, SameFloatBits(
                    ApplyTerrainBrushToHeight(BrushType::Raise, 3.0f, 0.0f, 1.0f, 0.0f, 0.5f, 0.0f),
                    3.0f));

    auto zeroTile = []() {
        TerrainTileData tile;
        tile.cell = CellCoord{0, 0};
        tile.heights.fill(0.0f);
        return tile;
    };
    auto heightAt = [](const TerrainTileData& tile, int col, int row) -> float {
        return tile.heights[static_cast<std::size_t>(row) * kTerrainTileGrid +
                            static_cast<std::size_t>(col)];
    };

    // Raise / Lower
    {
        TerrainTileData tile = zeroTile();
        const TerrainTileData copy = tile;
        tile.ApplyBrush(BrushType::Raise, 8.0f, 8.0f, 2.0f, 2.0f, 0.5f);
        TT_CHECK(t, heightAt(tile, 8, 8) == 1.0f);
        TT_CHECK(t, std::abs(heightAt(tile, 9, 8) - 0.5f) < 1.0e-6f);
        TT_CHECK(t, SameFloatBits(heightAt(tile, 10, 8), 0.0f));
        TT_CHECK(t, SameFloatBits(heightAt(tile, 0, 0), 0.0f));
        TT_CHECK(t, tile.weights == copy.weights && tile.layers == copy.layers &&
                       tile.layerCount == copy.layerCount && tile.tint == copy.tint &&
                       tile.receiveLight == copy.receiveLight);
        TerrainTileData lower = zeroTile();
        lower.ApplyBrush(BrushType::Lower, 8.0f, 8.0f, 2.0f, 2.0f, 0.5f);
        TT_CHECK(t, heightAt(lower, 8, 8) == -1.0f);
        TT_CHECK(t, std::abs(heightAt(lower, 9, 8) + 0.5f) < 1.0e-6f);
        TT_CHECK(t, SameFloatBits(heightAt(lower, 10, 8), 0.0f));
    }

    // 无效参数逐位不变
    {
        TerrainTileData tile = zeroTile();
        tile.heights[0] = 2.25f;
        const auto before = tile.heights;
        tile.ApplyBrush(BrushType::Raise, 8.0f, 8.0f, 0.0f, 2.0f, 0.5f);
        tile.ApplyBrush(BrushType::Raise, 8.0f, 8.0f, 2.0f, 0.0f, 0.5f);
        tile.ApplyBrush(BrushType::Raise, 8.0f, 8.0f, 2.0f, 2.0f, 0.0f);
        tile.ApplyBrush(BrushType::Raise, std::numeric_limits<float>::quiet_NaN(), 8.0f, 2.0f, 2.0f,
                        0.5f);
        tile.ApplyBrush(BrushType::Raise, 8.0f, 8.0f,
                        std::numeric_limits<float>::quiet_NaN(), 2.0f, 0.5f);
        tile.FlattenTo(8.0f, 8.0f, 0.0f);
        tile.FlattenTo(std::numeric_limits<float>::quiet_NaN(), 8.0f, 2.0f);
        TT_CHECK(t, std::memcmp(tile.heights.data(), before.data(), sizeof(before)) == 0);
    }

    // Smooth：spike 向邻均收敛；平地形逐位不变
    {
        TerrainTileData tile = zeroTile();
        tile.heights[static_cast<std::size_t>(8) * kTerrainTileGrid + 8u] = 4.0f;
        tile.ApplyBrush(BrushType::Smooth, 8.0f, 8.0f, 2.0f, 2.0f, 0.5f);
        TT_CHECK(t, SameFloatBits(heightAt(tile, 8, 8), 0.0f));
        TT_CHECK(t, std::abs(heightAt(tile, 9, 8) - 0.5f) < 1.0e-6f);
        TT_CHECK(t, SameFloatBits(heightAt(tile, 10, 8), 0.0f));

        TerrainTileData flat = zeroTile();
        flat.heights.fill(3.3f);
        const auto flatBefore = flat.heights;
        flat.ApplyBrush(BrushType::Smooth, 8.25f, 8.25f, 3.0f, 5.0f, 0.2f);
        TT_CHECK(t, std::memcmp(flat.heights.data(), flatBefore.data(), sizeof(flatBefore)) == 0);
    }

    // Flatten / FlattenTo：向采样中心高度收敛，半径外逐位不变
    {
        TerrainTileData slope = zeroTile();
        for (int row = 0; row < kTerrainTileGrid; ++row) {
            for (int col = 0; col < kTerrainTileGrid; ++col) {
                slope.heights[static_cast<std::size_t>(row) * kTerrainTileGrid +
                              static_cast<std::size_t>(col)] =
                    static_cast<float>(col) + 2.0f * static_cast<float>(row);
            }
        }
        TerrainTileData flattened = slope;
        flattened.FlattenTo(8.0f, 8.0f, 2.0f);
        TT_CHECK(t, heightAt(flattened, 8, 8) == 24.0f);
        TT_CHECK(t, std::abs(heightAt(flattened, 9, 8) - 24.5f) < 1.0e-6f);
        TT_CHECK(t, SameFloatBits(heightAt(flattened, 10, 8), 26.0f));

        TerrainTileData brushFlat = slope;
        brushFlat.ApplyBrush(BrushType::Flatten, 8.0f, 8.0f, 2.0f, 1.0f, 1.0f);
        TT_CHECK(t, heightAt(brushFlat, 8, 8) == 24.0f);
        TT_CHECK(t, std::abs(heightAt(brushFlat, 9, 8) - 24.5f) < 1.0e-6f);
        TT_CHECK(t, SameFloatBits(heightAt(brushFlat, 10, 8), 26.0f));
    }
}

} // namespace


// ---- M17.4 权重层：顶点权重进网格/LOD + 高度图重采样双线性与无缝边界 ----

void TestTerrainLayerWeightsMesh(TestContext& t) {
    TerrainTileData tile = MakeFixtureTile(CellCoord{0, 0}, "textures/terrain/a.png", 4.0f);
    tile.layerCount = 4;
    tile.layers[1].texturePath = "textures/terrain/b.png";
    tile.layers[1].uvScale = 2.5f;
    tile.layers[2].texturePath.clear();
    tile.layers[2].uvScale = 4.0f;
    tile.layers[3].texturePath = "textures/terrain/d.png";
    tile.layers[3].uvScale = 16.0f;
    for (std::size_t v = 0; v < kTerrainTileVertices; ++v) {
        const u8 w0 = static_cast<u8>(v % 60u);
        const u8 w1 = static_cast<u8>((v * 3u) % 50u);
        const u8 w2 = static_cast<u8>((v * 5u) % 40u);
        const u8 w3 = static_cast<u8>(255u - w0 - w1 - w2);
        tile.weights[v * 4u + 0u] = w0;
        tile.weights[v * 4u + 1u] = w1;
        tile.weights[v * 4u + 2u] = w2;
        tile.weights[v * 4u + 3u] = w3;
    }

    // 1) 编解码权重区逐字节往返（满 4 层 / 混合权重）。
    const std::vector<u8> encoded = EncodeTerrainTile(tile);
    TT_CHECK(t, !encoded.empty());
    TT_CHECK(t, encoded.size() ==
                   kTerrainTileHeaderSize + tile.layers[0].texturePath.size() +
                       tile.layers[1].texturePath.size() + tile.layers[3].texturePath.size() +
                       kTerrainTileHeightBytes + kTerrainTileWeightBytes);
    TerrainTileData decoded;
    std::string decodeError;
    TT_CHECK(t, DecodeTerrainTile(encoded, decoded, &decodeError));
    TT_CHECK(t, decodeError.empty());
    TT_CHECK(t, decoded == tile);
    const std::size_t weightsOffset = kTerrainTileHeaderSize + tile.layers[0].texturePath.size() +
                                      tile.layers[1].texturePath.size() +
                                      tile.layers[3].texturePath.size() + kTerrainTileHeightBytes;
    TT_CHECK(t, std::memcmp(encoded.data() + weightsOffset, tile.weights.data(),
                            kTerrainTileWeightBytes) == 0);
    TT_CHECK(t, std::memcmp(decoded.weights.data(), tile.weights.data(), kTerrainTileWeightBytes) ==
                   0);
    TT_CHECK(t, EncodeTerrainTile(decoded) == encoded);

    // 2) LOD0 网格顶点权重与 tile 权重逐字节一致；默认网格权重 (255,0,0,0)。
    TT_CHECK(t, sizeof(MeshVertex) == 36);
    const MeshData lod0 = MakeTerrainTileMeshData(tile);
    bool lod0WeightsOk = lod0.vertices.size() == kTerrainTileVertices;
    for (std::size_t i = 0; i < lod0.vertices.size() && lod0WeightsOk; ++i) {
        const glm::u8vec4 expected{tile.weights[i * 4u + 0u], tile.weights[i * 4u + 1u],
                                   tile.weights[i * 4u + 2u], tile.weights[i * 4u + 3u]};
        if (lod0.vertices[i].weights != expected) {
            lod0WeightsOk = false;
        }
    }
    TT_CHECK(t, lod0WeightsOk);

    const MeshData box = MakeBoxMeshData();
    bool boxWeightsOk = !box.vertices.empty();
    for (const MeshVertex& vertex : box.vertices) {
        boxWeightsOk = boxWeightsOk &&
                       vertex.weights == glm::u8vec4{255, 0, 0, 0};
    }
    TT_CHECK(t, boxWeightsOk);
    const MeshData plane = MakePlaneMeshData(2.0f, 2.0f, 4);
    bool planeWeightsOk = !plane.vertices.empty();
    for (const MeshVertex& vertex : plane.vertices) {
        planeWeightsOk = planeWeightsOk &&
                         vertex.weights == glm::u8vec4{255, 0, 0, 0};
    }
    TT_CHECK(t, planeWeightsOk);
    const MeshData quad = MakeQuadMeshData();
    bool quadWeightsOk = !quad.vertices.empty();
    for (const MeshVertex& vertex : quad.vertices) {
        quadWeightsOk = quadWeightsOk &&
                        vertex.weights == glm::u8vec4{255, 0, 0, 0};
    }
    TT_CHECK(t, quadWeightsOk);

    // 3) LOD1/LOD2 粗网格顶点按采样点复制权重；裙边底顶点继承顶顶点权重。
    for (int lod = 1; lod < kTerrainLodLevelCount; ++lod) {
        const int stride = TerrainLodStride(lod);
        const int n = TerrainLodGridSize(lod);
        TerrainMeshOptions options;
        options.lodLevel = lod;
        options.includeSkirt = true;
        options.skirtSides = 0xFu;
        options.skirtDepth = 1.0f;
        const MeshData coarse = BuildTerrainMesh(tile, options);
        const std::size_t baseCount = static_cast<std::size_t>(n) * static_cast<std::size_t>(n);
        bool coarseWeightsOk = coarse.vertices.size() > baseCount;
        for (int row = 0; row < n && coarseWeightsOk; ++row) {
            for (int col = 0; col < n; ++col) {
                const std::size_t index =
                    static_cast<std::size_t>(row) * static_cast<std::size_t>(n) +
                    static_cast<std::size_t>(col);
                const std::size_t heightIndex =
                    static_cast<std::size_t>(row * stride) * static_cast<std::size_t>(kTerrainTileGrid) +
                    static_cast<std::size_t>(col * stride);
                const glm::u8vec4 expected{tile.weights[heightIndex * 4u + 0u],
                                           tile.weights[heightIndex * 4u + 1u],
                                           tile.weights[heightIndex * 4u + 2u],
                                           tile.weights[heightIndex * 4u + 3u]};
                if (coarse.vertices[index].weights != expected) {
                    coarseWeightsOk = false;
                    break;
                }
            }
        }
        TT_CHECK(t, coarseWeightsOk);
        if (coarseWeightsOk) {
            // 裙边第一条（side 0 的 i=0）底顶点继承顶顶点 0 的权重。
            TT_CHECK(t, coarse.vertices[baseCount].weights == coarse.vertices[0].weights);
        }
    }
}

void TestHeightmapImportCore(TestContext& t) {
    Image16Gray image;
    image.width = 32;
    image.height = 32;
    image.pixels.resize(static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height));
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            image.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) +
                         static_cast<std::size_t>(x)] =
                static_cast<u16>(static_cast<unsigned>(x + y * image.width) * 60u);
        }
    }

    HeightmapImportOptions options;
    options.heightScale = 16.0f;
    options.baseHeight = 1.0f;
    options.layerTexturePaths[0] = "textures/terrain/checker_a.png";
    options.layerTexturePaths[1] = "textures/terrain/checker_b.png";
    options.layerUvScales = {8.0f, 4.0f, 8.0f, 8.0f};
    options.centerOrigin = false;
    options.originCellX = 0;
    options.originCellY = 0;

    std::vector<TerrainTileData> tiles;
    HeightmapImportStats stats;
    std::string error;
    TT_CHECK(t, BuildTerrainTilesFromHeightmap16(image, options, tiles, &stats, &error));
    TT_CHECK(t, error.empty());
    TT_CHECK(t, stats.sourceWidth == 32 && stats.sourceHeight == 32);
    TT_CHECK(t, stats.sampleGridX == 33 && stats.sampleGridY == 33);
    TT_CHECK(t, stats.tilesX == 2 && stats.tilesY == 2);
    TT_CHECK(t, stats.cells == 4);
    TT_CHECK(t, stats.minHeight > 0.9f && stats.maxHeight > stats.minHeight);
    TT_CHECK(t, tiles.size() == 4u);

    bool tileShapesOk = true;
    bool weightsOk = true;
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const TerrainTileData& tile = tiles[i];
        if (tile.cell.x != static_cast<int>(i % 2u) || tile.cell.y != static_cast<int>(i / 2u)) {
            tileShapesOk = false;
        }
        if (tile.layerCount != 2u ||
            tile.layers[0].texturePath != "textures/terrain/checker_a.png" ||
            !SameFloatBits(tile.layers[0].uvScale, 8.0f) ||
            tile.layers[1].texturePath != "textures/terrain/checker_b.png" ||
            !SameFloatBits(tile.layers[1].uvScale, 4.0f) ||
            tile.layers[2].texturePath != "" || tile.layers[2].uvScale != 0.0f ||
            tile.layers[3].texturePath != "" || tile.layers[3].uvScale != 0.0f) {
            tileShapesOk = false;
        }
        for (std::size_t v = 0; v < kTerrainTileVertices; ++v) {
            if (tile.weights[v * 4u + 0u] != 255u || tile.weights[v * 4u + 1u] != 0u ||
                tile.weights[v * 4u + 2u] != 0u || tile.weights[v * 4u + 3u] != 0u) {
                weightsOk = false;
            }
        }
    }
    TT_CHECK(t, tileShapesOk);
    TT_CHECK(t, weightsOk);

    // 1 m 采样网格：相邻 tile 共享边界高度逐位一致（含四角交点）。
    bool seamOk = true;
    const auto heightAt = [&tiles](int tx, int ty, int col, int row) -> float {
        const TerrainTileData& tile = tiles[static_cast<std::size_t>(ty * 2 + tx)];
        return tile.heights[static_cast<std::size_t>(row) * static_cast<std::size_t>(kTerrainTileGrid) +
                            static_cast<std::size_t>(col)];
    };
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        if (!SameFloatBits(heightAt(0, 0, 16, row), heightAt(1, 0, 0, row)) ||
            !SameFloatBits(heightAt(0, 1, 16, row), heightAt(1, 1, 0, row))) {
            seamOk = false;
        }
    }
    for (int col = 0; col < kTerrainTileGrid; ++col) {
        if (!SameFloatBits(heightAt(0, 0, col, 16), heightAt(0, 1, col, 0)) ||
            !SameFloatBits(heightAt(1, 0, col, 16), heightAt(1, 1, col, 0))) {
            seamOk = false;
        }
    }
    const float corner = heightAt(0, 0, 16, 16);
    TT_CHECK(t, SameFloatBits(corner, heightAt(1, 0, 0, 16)) &&
                   SameFloatBits(corner, heightAt(0, 1, 16, 0)) &&
                   SameFloatBits(corner, heightAt(1, 1, 0, 0)));
    TT_CHECK(t, seamOk);

    // 居中口径：2×2 tile → cell (-1,-1)..(0,0)。
    options.centerOrigin = true;
    TT_CHECK(t, BuildTerrainTilesFromHeightmap16(image, options, tiles, nullptr, &error));
    TT_CHECK(t, tiles.size() == 4u && tiles.front().cell == CellCoord{-1, -1} &&
                   tiles.back().cell == CellCoord{0, 0});

    // 非法输入：空图 / 非有限缩放。
    Image16Gray empty;
    TT_CHECK(t, !BuildTerrainTilesFromHeightmap16(empty, options, tiles, nullptr, &error));
    TT_CHECK(t, !error.empty());
    HeightmapImportOptions badOptions = options;
    badOptions.heightScale = std::numeric_limits<float>::quiet_NaN();
    TT_CHECK(t, !BuildTerrainTilesFromHeightmap16(image, badOptions, tiles, nullptr, &error));
}

// ---- M17.5 地形碰撞网格与静态凹三角网格物理 ------------------------------------

void TestTerrainCollisionMesh(TestContext& t) {
    const TerrainTileData tile = MakeFixtureTile(CellCoord{-2, -3});
    const TerrainCollisionMesh collision = BuildTerrainCollisionMesh(tile);
    const MeshData renderMesh = MakeTerrainTileMeshData(tile);
    TT_CHECK(t, collision.vertices.size() == kTerrainTileVertices);
    TT_CHECK(t, collision.indices.size() == 512u * 3u);
    TT_CHECK(t, collision.vertices.size() == renderMesh.vertices.size());
    TT_CHECK(t, collision.indices == renderMesh.indices);

    bool verticesExact = true;
    for (std::size_t i = 0; i < collision.vertices.size() && i < renderMesh.vertices.size(); ++i) {
        if (!EqualVec3Exact(collision.vertices[i], renderMesh.vertices[i].position)) {
            verticesExact = false;
            break;
        }
    }
    TT_CHECK(t, verticesExact);

    // 全部三角形 +Y 朝上（CCW 单面），且世界坐标落在 cell 原点偏移后的范围。
    bool windingOk = collision.indices.size() % 3u == 0u;
    for (std::size_t i = 0; i + 2u < collision.indices.size() && windingOk; i += 3u) {
        const glm::vec3& a = collision.vertices[collision.indices[i + 0u]];
        const glm::vec3& b = collision.vertices[collision.indices[i + 1u]];
        const glm::vec3& c = collision.vertices[collision.indices[i + 2u]];
        if (glm::cross(b - a, c - a).y <= 0.0f) {
            windingOk = false;
        }
    }
    TT_CHECK(t, windingOk);
    const glm::vec3 origin = CellOrigin(tile.cell);
    TT_CHECK(t, EqualVec3Exact(collision.vertices.front(),
                               glm::vec3{origin.x, tile.heights[0], origin.z}));
    const std::size_t lastIndex = collision.vertices.size() - 1u;
    TT_CHECK(t, EqualVec3Exact(collision.vertices[lastIndex],
                               glm::vec3{origin.x + static_cast<float>(kTerrainCellQuads) *
                                                        kTerrainVertexPitch,
                                         tile.heights[lastIndex],
                                         origin.z + static_cast<float>(kTerrainCellQuads) *
                                                        kTerrainVertexPitch}));

    // 相邻 tile（含负坐标）共享边界顶点逐位一致。
    const TerrainTileData left = MakeFixtureTile(CellCoord{-1, 0});
    const TerrainTileData right = MakeFixtureTile(CellCoord{0, 0});
    const TerrainCollisionMesh leftMesh = BuildTerrainCollisionMesh(left);
    const TerrainCollisionMesh rightMesh = BuildTerrainCollisionMesh(right);
    const TerrainTileData north = MakeFixtureTile(CellCoord{0, 1});
    const TerrainCollisionMesh northMesh = BuildTerrainCollisionMesh(north);
    bool seamX = true;
    bool seamZ = true;
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        const std::size_t leftEdge =
            static_cast<std::size_t>(row) * kTerrainTileGrid + (kTerrainTileGrid - 1);
        const std::size_t rightEdge = static_cast<std::size_t>(row) * kTerrainTileGrid;
        seamX = seamX && EqualVec3Exact(leftMesh.vertices[leftEdge], rightMesh.vertices[rightEdge]);
    }
    for (int col = 0; col < kTerrainTileGrid; ++col) {
        const std::size_t southEdge =
            static_cast<std::size_t>(kTerrainTileGrid - 1) * kTerrainTileGrid +
            static_cast<std::size_t>(col);
        const std::size_t northEdge = static_cast<std::size_t>(col);
        seamZ = seamZ && EqualVec3Exact(rightMesh.vertices[southEdge],
                                        northMesh.vertices[northEdge]);
    }
    TT_CHECK(t, seamX);
    TT_CHECK(t, seamZ);
    TT_CHECK(t, leftMesh.indices.size() == rightMesh.indices.size() &&
                   rightMesh.indices.size() == northMesh.indices.size());
}

void TestTerrainCollisionPhysics(TestContext& t) {
    const TerrainTileData tile = MakeFixtureTile(CellCoord{0, 0});
    const TerrainCollisionMesh collision = BuildTerrainCollisionMesh(tile);
    const float flatY = tile.heights[2u * kTerrainTileGrid + 2u]; // (2,2) 在夹具中央平地内

    ShapeDesc3D meshDesc;
    meshDesc.type = ShapeType3D::ConcaveMesh;
    meshDesc.meshVertices = collision.vertices.data();
    meshDesc.meshIndices = collision.indices.data();
    meshDesc.meshVertexCount = static_cast<u32>(collision.vertices.size());
    meshDesc.meshTriangleCount = static_cast<u32>(collision.indices.size() / 3u);
    TT_CHECK(t, ValidateShapeDesc3D(meshDesc));
    TT_CHECK(t, IsShapeCompatibleWithBody(ShapeType3D::ConcaveMesh, BodyType::Static));
    TT_CHECK(t, !IsShapeCompatibleWithBody(ShapeType3D::ConcaveMesh, BodyType::Dynamic));
    TT_CHECK(t, !IsShapeCompatibleWithBody(ShapeType3D::ConcaveMesh, BodyType::Kinematic));
    TT_CHECK(t, IsShapeCompatibleWithBody(ShapeType3D::Mesh, BodyType::Static));

    ShapeDesc3D tooFew = meshDesc;
    tooFew.meshVertexCount = 2;
    TT_CHECK(t, !ValidateShapeDesc3D(tooFew));
    const u32 badIndices[3] = {0u, 1u, 9999u};
    ShapeDesc3D badIndex = meshDesc;
    badIndex.meshIndices = badIndices;
    badIndex.meshTriangleCount = 1;
    TT_CHECK(t, !ValidateShapeDesc3D(badIndex));

    PhysicsSettings3D settings{};
    auto world = CreatePhysicsWorld3D(settings);
    TT_CHECK(t, world != nullptr);
    if (world == nullptr) {
        return;
    }
    BodyDesc3D groundDesc;
    groundDesc.type = BodyType::Static;
    const BodyHandle ground = world->CreateBody(groundDesc);
    TT_CHECK(t, !ground.IsNull());
    const ShapeId meshShape = world->AddShape(ground, meshDesc);
    TT_CHECK(t, !meshShape.IsNull());

    // 射线自上而下命中凹三角网格，法线朝上。
    Ray3D ray;
    ray.origin = glm::vec3{2.0f, 10.0f, 2.0f};
    ray.direction = glm::vec3{0.0f, -1.0f, 0.0f};
    HitInfo3D hit;
    TT_CHECK(t, world->Raycast(ray, 20.0f, 0xFFFFFFFFu, hit));
    TT_CHECK(t, std::abs(hit.point.y - flatY) < 0.05f);
    TT_CHECK(t, std::abs(hit.distance - (10.0f - flatY)) < 0.05f);
    TT_CHECK(t, hit.normal.y > 0.5f);

    // 动态 Box 从地形 +5 m 落到地形上停住。
    BodyDesc3D boxDesc;
    boxDesc.type = BodyType::Dynamic;
    boxDesc.position = glm::vec3{2.0f, flatY + 5.0f, 2.0f};
    const BodyHandle box = world->CreateBody(boxDesc);
    TT_CHECK(t, !box.IsNull());
    ShapeDesc3D boxShape;
    boxShape.type = ShapeType3D::Box;
    boxShape.halfExtents = glm::vec3{0.4f, 0.4f, 0.4f};
    boxShape.density = 1.0f;
    boxShape.friction = 0.5f;
    boxShape.restitution = 0.05f;
    TT_CHECK(t, !world->AddShape(box, boxShape).IsNull());
    for (int i = 0; i < 600; ++i) {
        world->Step(1.0f / 60.0f);
    }
    const BodyState3D boxState = world->GetState(box);
    TT_CHECK(t, boxState.position.y > flatY + 0.30f && boxState.position.y < flatY + 0.55f);
    TT_CHECK(t, std::abs(boxState.linearVelocity.y) < 0.2f);

    // 凹网格仅静态：动态刚体 AddShape 拒绝。
    BodyDesc3D dynamicDesc;
    dynamicDesc.type = BodyType::Dynamic;
    dynamicDesc.position = glm::vec3{0.0f, 2.0f, 0.0f};
    const BodyHandle dynamicBody = world->CreateBody(dynamicDesc);
    TT_CHECK(t, !dynamicBody.IsNull());
    TT_CHECK(t, world->AddShape(dynamicBody, meshDesc).IsNull());

    // 凸 Mesh 回归：4 顶点四面体静态体仍可建。
    static const std::array<glm::vec3, 4> tetra = {
        glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{1.0f, 0.0f, 0.0f},
        glm::vec3{0.0f, 1.0f, 0.0f}, glm::vec3{0.0f, 0.0f, 1.0f}};
    static const std::array<u32, 12> tetraIndices = {0u, 2u, 1u, 0u, 1u, 3u,
                                                     1u, 2u, 3u, 2u, 0u, 3u};
    ShapeDesc3D convexDesc;
    convexDesc.type = ShapeType3D::Mesh;
    convexDesc.meshVertices = tetra.data();
    convexDesc.meshIndices = tetraIndices.data();
    convexDesc.meshVertexCount = static_cast<u32>(tetra.size());
    convexDesc.meshTriangleCount = static_cast<u32>(tetraIndices.size() / 3u);
    TT_CHECK(t, ValidateShapeDesc3D(convexDesc));
    BodyDesc3D convexBodyDesc;
    convexBodyDesc.type = BodyType::Static;
    convexBodyDesc.position = glm::vec3{10.0f, 0.0f, 0.0f};
    const BodyHandle convexBody = world->CreateBody(convexBodyDesc);
    TT_CHECK(t, !convexBody.IsNull());
    TT_CHECK(t, !world->AddShape(convexBody, convexDesc).IsNull());
}

void TestTerrainColliderJson(TestContext& t) {
    ShapeType3D parsed = ShapeType3D::Box;
    TT_CHECK(t, Collider3D::ParseShape("concave_mesh", parsed));
    TT_CHECK(t, parsed == ShapeType3D::ConcaveMesh);
    TT_CHECK(t, std::string(Collider3D::ShapeName(ShapeType3D::ConcaveMesh)) == "concave_mesh");

    Collider3D collider;
    collider.shape = ShapeType3D::ConcaveMesh;
    collider.meshVertices = {glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{1.0f, 0.0f, 0.0f},
                             glm::vec3{0.0f, 0.0f, 1.0f}};
    collider.meshIndices = {0u, 1u, 2u};
    collider.isTrigger = true;
    collider.friction = 0.75f;
    nlohmann::json json;
    collider.ToJson(json);
    Collider3D loaded;
    loaded.FromJson(json);
    TT_CHECK(t, loaded.shape == ShapeType3D::ConcaveMesh);
    TT_CHECK(t, loaded.meshVertices == collider.meshVertices);
    TT_CHECK(t, loaded.meshIndices == collider.meshIndices);
    TT_CHECK(t, loaded.isTrigger);
    TT_CHECK(t, std::abs(loaded.friction - 0.75f) < 1.0e-6f);
    TT_CHECK(t, Collider3D::ValidateShape(loaded.ToShapeDesc3D()));

    // 非法凹网格索引 → 回退默认 Box。
    nlohmann::json broken = json;
    broken["meshIndices"] = nlohmann::json::array({0, 1, 999});
    Collider3D fallback;
    fallback.FromJson(broken);
    TT_CHECK(t, fallback.shape == ShapeType3D::Box);
    TT_CHECK(t, fallback.meshVertices.empty() && fallback.meshIndices.empty());
}

int RunTerrainSelfTest() {
    std::printf("[TerrainSelfTest] 以下 ERROR 为故意注入坏 TERRAIN 数据的预期日志（验证拒载路径）：\n");
    TestContext t;
    TestTerrainTileMetrics(t);
    TestSplitAndMeshEquality(t);
    TestTerrainEncodeDecode(t);
    TestTerrainInsidePackage(t);
    TestTerrainTileSample(t);
    TestTerrainBrushMath(t);
    TestTerrainCodecV2(t);
    TestTerrainV1Compat(t);
    TestTerrainLod(t);
    TestTerrainLayerWeightsMesh(t);
    TestHeightmapImportCore(t);
    TestWorldDemoGeneration(t);
    TestTerrainCollisionMesh(t);
    TestTerrainCollisionPhysics(t);
    TestTerrainColliderJson(t);
    std::printf("[TerrainSelfTest] TerrainTile/Codec/WorldGen checks=%d failures=%d\n", t.checks,
                t.failures);
    std::printf("[TerrainSelfTest] %s\n", t.failures == 0 ? "PASS" : "FAIL");
    return t.failures;
}

} // namespace gs::editor
