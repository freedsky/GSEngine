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
#include "editor/core/WorldGen.h"
#include "foundation/TerrainFixture.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/TerrainPatch.h"
#include "foundation/World/WorldIndex.h"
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
            TerrainPatch patch;
            if (!DecodeTerrainPatch(terrainSegment->payload, patch, &error) ||
                !patch.HasValidShape()) {
                packagesValid = false;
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

} // namespace

int RunTerrainSelfTest() {
    std::printf("[TerrainSelfTest] 以下 ERROR 为故意注入坏 TERRAIN 数据的预期日志（验证拒载路径）：\n");
    TestContext t;
    TestSplitAndMeshEquality(t);
    TestTerrainEncodeDecode(t);
    TestTerrainInsidePackage(t);
    TestWorldDemoGeneration(t);
    std::printf("[TerrainSelfTest] TerrainPatch/WorldGen checks=%d failures=%d\n", t.checks,
                t.failures);
    std::printf("[TerrainSelfTest] %s\n", t.failures == 0 ? "PASS" : "FAIL");
    return t.failures;
}

} // namespace gs::editor
