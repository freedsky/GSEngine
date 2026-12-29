#include "editor/core/WorldEditSelfTest.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "editor/core/EditorSettings.h"
#include "editor/core/HeightmapImport.h"
#include "editor/core/PlayModeController.h"
#include "editor/core/Selection.h"
#include "editor/core/TerrainEdit.h"
#include "editor/core/UndoStack.h"
#include "editor/core/WorldFileService.h"
#include "editor/core/WorldReport.h"
#include "foundation/PhysicsFactory.h"
#include "foundation/Terrain/TerrainCodec.h"
#include "foundation/Terrain/TerrainLod.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/TerrainFixture.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/TerrainPatch.h"
#include "foundation/World/StreamScheduler.h"
#include "foundation/World/WorldIndex.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/Terrain/TerrainSystem.h"
#include "framework/World/WorldHost.h"
#include "framework/physics/Collider3D.h"
#include "framework/physics/PhysicsSystem3D.h"
#include "framework/physics/Rigidbody3D.h"
#include "physics/IPhysicsWorld3D.h"
#include "physics/PhysicsSettings.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

using Json = nlohmann::json;

int g_EditSinkErrors = 0;
int g_EditSinkWarns = 0;

void EditSelfTestSink(void* /*user*/, LogLevel level, std::string_view /*message*/) {
    if (level == LogLevel::Error || level == LogLevel::Fatal) {
        ++g_EditSinkErrors;
    } else if (level == LogLevel::Warn) {
        ++g_EditSinkWarns;
    }
}

struct TestContext {
    int checks = 0;
    int failures = 0;

    void Check(bool ok, const char* what, int line) {
        ++checks;
        if (!ok) {
            ++failures;
            std::printf("[WorldEditSelfTest] FAIL (line %d): %s\n", line, what);
        }
    }
};

#define ET_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

const std::string kTempDir = "edit_selftest_world";

void CleanTempDir() {
    const auto cleanList = [](const std::string& dir) {
        if (const auto entries = FileSystem::ListDirectory(dir)) {
            for (const FileSystem::DirEntry& entry : *entries) {
                if (!entry.isDirectory) {
                    (void)FileSystem::RemoveFile(dir + "/" + entry.name);
                }
            }
        }
    };
    cleanList(kTempDir + "/cells");
    cleanList(kTempDir);
    (void)FileSystem::RemoveEmptyDirectory(kTempDir + "/cells");
    (void)FileSystem::RemoveEmptyDirectory(kTempDir);
}

using PackageMap = std::map<CellCoord, std::vector<u8>>;

PackageMap ReadAllPackages(const std::string& dir, const WorldIndex& index, bool* allOk = nullptr) {
    PackageMap out;
    bool ok = true;
    for (const WorldCellEntry& entry : index.cells) {
        const auto bytes = FileSystem::ReadBinary(dir + "/" + entry.package);
        if (!bytes.has_value()) {
            ok = false;
            continue;
        }
        out[entry.coord] = *bytes;
    }
    if (allOk != nullptr) {
        *allOk = ok;
    }
    return out;
}

bool StreamSettled(const StreamStats& stats) {
    return stats.stateCounts[static_cast<int>(CellState::IoInFlight)] == 0 &&
           stats.stateCounts[static_cast<int>(CellState::Decoded)] == 0 &&
           stats.stateCounts[static_cast<int>(CellState::Mounting)] == 0 &&
           stats.stateCounts[static_cast<int>(CellState::Unloading)] == 0 &&
           stats.submitQueue == 0 && stats.mountQueue == 0 && stats.unmountQueue == 0 &&
           stats.pendingIoResults == 0 &&
           stats.stateCounts[static_cast<int>(CellState::Mounted)] > 0;
}

// 帧循环按真实 1ms 节拍推进：CellIO 结果由后台 worker 线程回传，Release 下空转 600 帧
// 不到 1ms，worker 来不及完成就被判定超时。不依赖被测代码，只放宽等待（上限约 0.9s 真实时间）。
bool SettleTerrain(TerrainSystem& terrain, const glm::vec3& anchor, int maxFrames = 900) {
    for (int i = 0; i < maxFrames; ++i) {
        terrain.Update(1.0f / 60.0f, anchor);
        if (terrain.IsSettled()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

bool Settle(WorldHost& host, const glm::vec3& anchor, int maxFrames = 900) {
    for (int i = 0; i < maxFrames; ++i) {
        host.Update(anchor, 1.0f / 60.0f);
        if (StreamSettled(host.Stats())) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

Entity* FindByName(Scene& scene, const std::string& name) {
    Entity* found = nullptr;
    scene.ForEachEntity([&](Entity& entity) {
        if (found == nullptr && entity.name == name) {
            found = &entity;
        }
    });
    return found;
}

bool ParseFragmentEntities(const CellPackage& package, Json& outEntities) {
    const CellSegment* segment = package.Find(CellSegmentType::Entities);
    if (segment == nullptr) {
        return false;
    }
    const std::string text(segment->payload.begin(), segment->payload.end());
    outEntities = Json::parse(text, nullptr, false);
    if (outEntities.is_discarded() || !outEntities.is_object()) {
        return false;
    }
    const auto it = outEntities.find("entities");
    return it != outEntities.end() && it->is_array();
}

std::set<std::string> EntityNamesInPackage(const CellPackage& package) {
    std::set<std::string> names;
    Json entities;
    if (ParseFragmentEntities(package, entities)) {
        for (const Json& item : entities["entities"]) {
            const auto nameIt = item.find("name");
            if (nameIt != item.end() && nameIt->is_string()) {
                names.insert(nameIt->get<std::string>());
            }
        }
    }
    return names;
}

bool ReadPackageFor(const std::string& dir, const WorldIndex& index, const CellCoord& coord,
                    CellPackage& out, std::vector<u8>* raw = nullptr) {
    const WorldCellEntry* entry = index.Find(coord);
    if (entry == nullptr) {
        return false;
    }
    const auto bytes = gs::FileSystem::ReadBinary(dir + "/" + entry->package);
    if (!bytes.has_value()) {
        return false;
    }
    if (raw != nullptr) {
        *raw = *bytes;
    }
    return CellPackage::Decode(*bytes, out);
}

bool FindEntityCell(const std::string& dir, const WorldIndex& index, const std::string& name,
                    CellCoord& out) {
    for (const WorldCellEntry& entry : index.cells) {
        CellPackage package;
        if (!ReadPackageFor(dir, index, entry.coord, package)) {
            continue;
        }
        if (EntityNamesInPackage(package).count(name) == 1) {
            out = entry.coord;
            return true;
        }
    }
    return false;
}

bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1.0e-4f) {
    return std::abs(a.x - b.x) <= eps && std::abs(a.y - b.y) <= eps &&
           std::abs(a.z - b.z) <= eps;
}

bool SameFloatBits(float a, float b) {
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

bool RendererMatchesTile(Entity* entity, const TerrainTileData& tile) {
    if (entity == nullptr) {
        return false;
    }
    MeshRenderer* renderer = entity->Get<MeshRenderer>();
    if (renderer == nullptr) {
        return false;
    }
    const auto pathAt = [&tile](int index) -> std::string {
        return index < static_cast<int>(tile.layerCount)
                   ? tile.layers[static_cast<std::size_t>(index)].texturePath
                   : std::string{};
    };
    const auto scaleAt = [&tile](int index) -> float {
        return index < static_cast<int>(tile.layerCount)
                   ? tile.layers[static_cast<std::size_t>(index)].uvScale
                   : 1.0f;
    };
    if (renderer->color.r != tile.tint.r || renderer->color.g != tile.tint.g ||
        renderer->color.b != tile.tint.b || renderer->color.a != tile.tint.a ||
        renderer->receiveLight != tile.receiveLight || renderer->texturePath != pathAt(0) ||
        renderer->layered != (tile.layerCount > 0)) {
        return false;
    }
    const float scales[4] = {scaleAt(0), scaleAt(1), scaleAt(2), scaleAt(3)};
    const float actual[4] = {renderer->layerUvScale.x, renderer->layerUvScale.y,
                             renderer->layerUvScale.z, renderer->layerUvScale.w};
    for (int i = 0; i < 4; ++i) {
        if (!SameFloatBits(scales[i], actual[i])) {
            return false;
        }
    }
    for (int i = 0; i < 3; ++i) {
        if (renderer->layerTexturePaths[static_cast<std::size_t>(i)] != pathAt(i + 1)) {
            return false;
        }
    }
    return true;
}

// ---- 4.1 打包：demo_models → 世界 -------------------------------------------------

void TestPackDemoModels(TestContext& t) {
    CleanTempDir();
    WorldPackStats stats;
    std::string error;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_models.scene", "models_test", kTempDir, &stats,
                                     &error, /*requireTerrain=*/false));
    ET_CHECK(t, error.empty());
    // demo_models 7 实体分布在 3 个 cell（(0,0) 相机/地面/箱、(‑1,0) 两个模型、(0,-1) 一个模型）
    // → 内容包围盒外扩 2 + 补齐到 8×8 = [-4,3]² 共 64 cell。
    ET_CHECK(t, stats.cells == 64);
    ET_CHECK(t, stats.terrainCells == 0);
    ET_CHECK(t, stats.entityCells > 0 && stats.entityCells <= 7);
    ET_CHECK(t, stats.entities == 7); // demo_models 7 实体（Camera/Ground/5 模型）
    ET_CHECK(t, stats.crossCellMoved == 0);
    ET_CHECK(t, stats.packageBytes > 0);

    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(kTempDir + "/models_test.world", index, &error));
    ET_CHECK(t, index.name == "models_test");
    ET_CHECK(t, index.CellCount() == 64);
    for (const WorldCellEntry& entry : index.cells) {
        ET_CHECK(t, entry.coord.x >= -4 && entry.coord.x <= 3);
        ET_CHECK(t, entry.coord.y >= -4 && entry.coord.y <= 3);
    }

    // 扫描全部包：实体总集合 = 7 个名字 + 7 个唯一 _uid；含实体段 cell 数 = stats.entityCells。
    std::set<std::string> allNames;
    std::set<long long> uids;
    int entityCells = 0;
    int emptyCells = 0;
    bool packagesValid = true;
    bool parentsTopLevel = true;
    for (const WorldCellEntry& entry : index.cells) {
        CellPackage package;
        if (!ReadPackageFor(kTempDir, index, entry.coord, package)) {
            packagesValid = false;
            continue;
        }
        if (package.segments.empty()) {
            ++emptyCells;
            continue;
        }
        Json entities;
        if (!ParseFragmentEntities(package, entities)) {
            packagesValid = false;
            continue;
        }
        ++entityCells;
        for (const Json& item : entities["entities"]) {
            const auto nameIt = item.find("name");
            if (nameIt != item.end() && nameIt->is_string()) {
                allNames.insert(nameIt->get<std::string>());
            }
            const auto uidIt = item.find("_uid");
            if (uidIt != item.end() && uidIt->is_number_integer()) {
                uids.insert(uidIt->get<long long>());
            }
            const auto transformIt = item.find("transform");
            if (transformIt == item.end() || !transformIt->is_object()) {
                parentsTopLevel = false;
                continue;
            }
            const auto parentIt = transformIt->find("parent");
            if (parentIt == transformIt->end() || !parentIt->is_number_integer() ||
                parentIt->get<int>() != 0) {
                parentsTopLevel = false;
            }
        }
    }
    ET_CHECK(t, packagesValid);
    ET_CHECK(t, entityCells == stats.entityCells);
    ET_CHECK(t, entityCells + emptyCells == 64);
    ET_CHECK(t, allNames.size() == 7);
    ET_CHECK(t, allNames.count("Camera") == 1);
    ET_CHECK(t, allNames.count("Ground") == 1);
    ET_CHECK(t, allNames.count("Crate_A") == 1);
    ET_CHECK(t, allNames.count("GlbCube_B") == 1);
    ET_CHECK(t, uids.size() == 7);
    ET_CHECK(t, parentsTopLevel);

    // 确定性：重复打包清单与全部包逐字节一致。
    const PackageMap firstPass = ReadAllPackages(kTempDir, index);
    const auto indexTextFirst = FileSystem::ReadText(kTempDir + "/models_test.world");
    WorldPackStats secondStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_models.scene", "models_test", kTempDir,
                                     &secondStats, &error, false));
    ET_CHECK(t, secondStats.packageBytes == stats.packageBytes);
    const auto indexTextSecond = FileSystem::ReadText(kTempDir + "/models_test.world");
    ET_CHECK(t, indexTextFirst.has_value() && indexTextSecond.has_value() &&
                   *indexTextFirst == *indexTextSecond);
    const PackageMap secondPass = ReadAllPackages(kTempDir, index);
    ET_CHECK(t, secondPass == firstPass);

    // 坏源场景失败并写 error。
    WorldPackStats badStats;
    std::string badError;
    ET_CHECK(t, !PackSceneFileToWorld("scenes/__no_such_scene__.scene", "bad", kTempDir, &badStats,
                                      &badError, false));
    ET_CHECK(t, !badError.empty());

    // 空场景打包拒绝（不再生成 64 个空 cell 的垃圾世界）。
    {
        Scene emptyScene("empty");
        WorldPackStats emptyStats;
        std::string emptyError;
        const std::string emptyDir = kTempDir + "/empty_world";
        ET_CHECK(t, !PackSceneToWorld(emptyScene, "world", emptyDir, &emptyStats, &emptyError,
                                      false));
        ET_CHECK(t, !emptyError.empty());
        ET_CHECK(t, !FileSystem::Exists(emptyDir));
    }

    // 世界清单路径解析：世界名 / 带 .world / 目录名 / 完整相对路径都能命中；未知名字给可用列表。
    {
        std::string resolveError;
        const std::string r1 = ResolveWorldPath("demo_models", &resolveError);
        ET_CHECK(t, r1.size() > 6);
        ET_CHECK(t, r1.find("worlds/demo_models/demo_models.world") != std::string::npos);
        ET_CHECK(t, ResolveWorldPath("demo_models.world", &resolveError) == r1);
        ET_CHECK(t, ResolveWorldPath("worlds/demo_models", &resolveError) == r1);
        ET_CHECK(t, ResolveWorldPath("worlds/demo_models/demo_models.world", &resolveError) == r1);
        resolveError.clear();
        const std::string badResolve = ResolveWorldPath("__no_such_world__", &resolveError);
        ET_CHECK(t, badResolve.empty());
        ET_CHECK(t, resolveError.find("可用") != std::string::npos);
        ET_CHECK(t, resolveError.find("demo_models") != std::string::npos);
    }
    CleanTempDir();
}

// ---- 4.1 打包：父子子树整体归位 + 跨 cell 上浮 WARN --------------------------------

void TestPackHierarchyCrossCell(TestContext& t) {
    CleanTempDir();
    Scene scene("hier");
    Entity& root = scene.CreateEntity("Root");
    root.transform.SetLocalPosition(glm::vec3{0.0f, 0.0f, 0.0f});
    Entity& child = scene.CreateEntity("Child");
    child.transform.SetParent(&root.transform);
    child.transform.SetLocalPosition(glm::vec3{20.0f, 2.0f, 0.0f}); // 世界中心在 cell (1,0)
    Entity& grand = scene.CreateEntity("Grand");
    grand.transform.SetParent(&child.transform);
    grand.transform.SetLocalPosition(glm::vec3{2.0f, 0.0f, 0.0f}); // 世界 (22,2,0) cell (1,0)
    Entity& far = scene.CreateEntity("Far");
    far.transform.SetLocalPosition(glm::vec3{8.0f, 0.0f, 8.0f}); // cell (0,0)
    scene.RefreshTransforms();

    const int warnsBefore = g_EditSinkWarns;
    WorldPackStats stats;
    std::string error;
    ET_CHECK(t, PackSceneToWorld(scene, "hier_test", kTempDir, &stats, &error, false));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, stats.entities == 4);
    ET_CHECK(t, stats.entityCells == 1); // 整棵子树归到根所在 cell (0,0)
    // Child / Grand 世界中心 cell 与子树根 Root 不同 → 逐个上浮并 WARN。
    ET_CHECK(t, stats.crossCellMoved == 2);
    ET_CHECK(t, g_EditSinkWarns - warnsBefore == 2);

    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(kTempDir + "/hier_test.world", index, &error));
    CellPackage originPkg;
    ET_CHECK(t, ReadPackageFor(kTempDir, index, CellCoord{0, 0}, originPkg));
    Json entities;
    ET_CHECK(t, ParseFragmentEntities(originPkg, entities));
    ET_CHECK(t, entities["entities"].size() == 4);
    // 片段内父子：按创建序 [Root, Child, Grand, Far]；parent 为片段内 1 起序号。
    std::map<std::string, int> parentOf;
    for (const Json& item : entities["entities"]) {
        parentOf[item["name"].get<std::string>()] = item["transform"]["parent"].get<int>();
    }
    ET_CHECK(t, parentOf["Root"] == 0);
    ET_CHECK(t, parentOf["Child"] == 1);
    ET_CHECK(t, parentOf["Grand"] == 2);
    ET_CHECK(t, parentOf["Far"] == 0);

    CellPackage neighborPkg;
    ET_CHECK(t, ReadPackageFor(kTempDir, index, CellCoord{1, 0}, neighborPkg));
    ET_CHECK(t, neighborPkg.Find(CellSegmentType::Entities) == nullptr);

    // requireTerrain=true：场景无地形夹具 → 失败并写 error。
    WorldPackStats failStats;
    std::string failError;
    ET_CHECK(t, !PackSceneToWorld(scene, "hier_req", kTempDir, &failStats, &failError, true));
    ET_CHECK(t, !failError.empty());
    CleanTempDir();
}

// ---- 4.2 / 4.4 脏 cell 回写 + 移动/删除/新建 ---------------------------------------

void TestDirtySaveRoundTrip(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_models.scene", "edit_test", kTempDir,
                                     &packStats, &error, false));
    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(kTempDir + "/edit_test.world", index, &error));
    const std::string indexPath = kTempDir + "/edit_test.world";
    const auto indexTextBaseline = FileSystem::ReadText(indexPath);
    const PackageMap baseline = ReadAllPackages(kTempDir, index);
    ET_CHECK(t, baseline.size() == 64);

    CellCoord crateCCell{};
    CellCoord crateBCell{};
    ET_CHECK(t, FindEntityCell(kTempDir, index, "Crate_C", crateCCell));
    ET_CHECK(t, FindEntityCell(kTempDir, index, "Crate_B", crateBCell));

    Scene scene("edit");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 3.0f, 0.0f}));
    ET_CHECK(t, host.MountedCells().size() >= 1);
    ET_CHECK(t, host.IsCellPinned(crateCCell) == false);
    ET_CHECK(t, host.IsDirty(crateCCell) == false);

    // ---- 编辑 1：cell 内移动 Crate_C → 仅其所属 cell 脏 + pinned ----
    Entity* crateC = FindByName(scene, "Crate_C");
    ET_CHECK(t, crateC != nullptr);
    if (crateC == nullptr) {
        CleanTempDir();
        return;
    }
    const u64 crateCUid = crateC->uid;
    crateC->transform.SetLocalPosition(glm::vec3{2.0f, 0.8f, 4.0f}); // 仍在 crateCCell 内
    ET_CHECK(t, host.SyncAfterEdit());
    ET_CHECK(t, host.IsDirty(crateCCell));
    ET_CHECK(t, host.IsCellPinned(crateCCell));
    ET_CHECK(t, host.DirtyCells() == std::vector<CellCoord>({crateCCell}));
    ET_CHECK(t, host.SyncAfterEdit() == false); // 幂等：再次同步无新增变更

    ET_CHECK(t, host.Save(&error));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, host.DirtyCells().empty());
    ET_CHECK(t, host.IsCellPinned(crateCCell) == false);
    {
        const PackageMap after = ReadAllPackages(kTempDir, index);
        ET_CHECK(t, after.size() == 64);
        int changed = 0;
        for (const auto& [coord, bytes] : after) {
            const auto it = baseline.find(coord);
            if (it == baseline.end() || it->second != bytes) {
                ++changed;
                ET_CHECK(t, coord == crateCCell);
            }
        }
        ET_CHECK(t, changed == 1); // 只有脏 cell 的包变了，其余 63 个逐字节不变
        const auto indexText = FileSystem::ReadText(indexPath);
        ET_CHECK(t, indexText.has_value() && indexTextBaseline.has_value() &&
                       *indexText == *indexTextBaseline);
    }

    // ---- 重开：编辑值保留、uid 不变 ----
    Scene scene2("edit2");
    WorldHost host2;
    ET_CHECK(t, host2.Open(indexPath, scene2, nullptr));
    ET_CHECK(t, Settle(host2, glm::vec3{0.0f, 3.0f, 0.0f}));
    Entity* crateC2 = FindByName(scene2, "Crate_C");
    ET_CHECK(t, crateC2 != nullptr);
    if (crateC2 == nullptr) {
        CleanTempDir();
        return;
    }
    ET_CHECK(t, crateC2->uid == crateCUid);
    ET_CHECK(t, NearVec3(crateC2->transform.WorldPosition3D(), glm::vec3{2.0f, 0.8f, 4.0f}));
    ET_CHECK(t, host2.IsDirty(crateCCell) == false);
    const PackageMap afterEdit1 = ReadAllPackages(kTempDir, index);

    // ---- 编辑 2：Crate_B 跨 cell 移动到 (1,-1) → 旧/新 cell 都脏 + pinned ----
    Entity* crateB = FindByName(scene2, "Crate_B");
    ET_CHECK(t, crateB != nullptr);
    if (crateB == nullptr) {
        CleanTempDir();
        return;
    }
    const CellCoord moveTarget{1, -1};
    crateB->transform.SetLocalPosition(glm::vec3{20.0f, 0.8f, -1.6f});
    ET_CHECK(t, host2.SyncAfterEdit());
    ET_CHECK(t, host2.IsDirty(crateBCell));
    ET_CHECK(t, host2.IsDirty(moveTarget));
    ET_CHECK(t, host2.IsCellPinned(crateBCell));
    ET_CHECK(t, host2.IsCellPinned(moveTarget));
    ET_CHECK(t, host2.Save(&error));
    {
        const PackageMap after = ReadAllPackages(kTempDir, index);
        std::set<CellCoord> changedCoords;
        for (const auto& [coord, bytes] : after) {
            const auto it = afterEdit1.find(coord);
            if (it == afterEdit1.end() || it->second != bytes) {
                changedCoords.insert(coord);
            }
        }
        ET_CHECK(t, changedCoords.size() == 2);
        ET_CHECK(t, changedCoords.count(crateBCell) == 1);
        ET_CHECK(t, changedCoords.count(moveTarget) == 1);
    }
    Scene scene3("edit3");
    WorldHost host3;
    ET_CHECK(t, host3.Open(indexPath, scene3, nullptr));
    ET_CHECK(t, Settle(host3, glm::vec3{0.0f, 3.0f, 0.0f}));
    Entity* crateB3 = FindByName(scene3, "Crate_B");
    ET_CHECK(t, crateB3 != nullptr);
    if (crateB3 != nullptr) {
        ET_CHECK(t, NearVec3(crateB3->transform.WorldPosition3D(), glm::vec3{20.0f, 0.8f, -1.6f}));
    }
    {
        CellPackage movedPkg;
        ET_CHECK(t, ReadPackageFor(kTempDir, index, moveTarget, movedPkg));
        ET_CHECK(t, EntityNamesInPackage(movedPkg).count("Crate_B") == 1);
        CellPackage oldPkg;
        ET_CHECK(t, ReadPackageFor(kTempDir, index, crateBCell, oldPkg));
        ET_CHECK(t, EntityNamesInPackage(oldPkg).count("Crate_B") == 0);
    }
    const PackageMap afterEdit2 = ReadAllPackages(kTempDir, index);

    // ---- 编辑 3：删除 Crate_C → 其 cell 脏；保存重开后实体消失 ----
    Entity* crateC3 = FindByName(scene3, "Crate_C");
    ET_CHECK(t, crateC3 != nullptr);
    if (crateC3 != nullptr) {
        scene3.DestroyEntity(crateC3->id);
        scene3.FlushPendingDestroy();
        ET_CHECK(t, host3.SyncAfterEdit());
        ET_CHECK(t, host3.DirtyCells() == std::vector<CellCoord>({crateCCell}));
        ET_CHECK(t, host3.Save(&error));
        const PackageMap after = ReadAllPackages(kTempDir, index);
        int changed = 0;
        for (const auto& [coord, bytes] : after) {
            const auto it = afterEdit2.find(coord);
            if (it == afterEdit2.end() || it->second != bytes) {
                ++changed;
                ET_CHECK(t, coord == crateCCell);
            }
        }
        ET_CHECK(t, changed == 1);
        Scene scene4("edit4");
        WorldHost host4;
        ET_CHECK(t, host4.Open(indexPath, scene4, nullptr));
        ET_CHECK(t, Settle(host4, glm::vec3{0.0f, 3.0f, 0.0f}));
        ET_CHECK(t, FindByName(scene4, "Crate_C") == nullptr);
        ET_CHECK(t, FindByName(scene4, "Crate_A") != nullptr);
    }

    // ---- 编辑 4：新建实体 → 已有空 cell (1,1) 脏；新 cell (25,25) 追加进清单 ----
    Scene scene5("edit5");
    WorldHost host5;
    ET_CHECK(t, host5.Open(indexPath, scene5, nullptr));
    ET_CHECK(t, Settle(host5, glm::vec3{0.0f, 3.0f, 0.0f}));
    const PackageMap beforeNew = ReadAllPackages(kTempDir, index);
    {
        Entity& box = scene5.CreateEntity("NewBox");
        box.transform.SetLocalPosition(glm::vec3{24.0f, 0.0f, 24.0f}); // cell (1,1) 空 cell
        auto& renderer = box.Add<MeshRenderer>();
        renderer.primitive = MeshRenderer::Primitive::Box;
        (void)renderer;
        ET_CHECK(t, host5.SyncAfterEdit());
        ET_CHECK(t, host5.DirtyCells() == std::vector<CellCoord>({CellCoord{1, 1}}));
        ET_CHECK(t, host5.Save(&error));
        const PackageMap after = ReadAllPackages(kTempDir, index);
        int changed = 0;
        for (const auto& [coord, bytes] : after) {
            const auto it = beforeNew.find(coord);
            if (it == beforeNew.end() || it->second != bytes) {
                ++changed;
                ET_CHECK(t, coord == CellCoord{1, 1});
            }
        }
        ET_CHECK(t, changed == 1);
        ET_CHECK(t, index.CellCount() == 64); // 已有 cell：清单不变
    }
    {
        Entity& out = scene5.CreateEntity("OutBox");
        out.transform.SetLocalPosition(glm::vec3{400.0f, 0.0f, 400.0f}); // cell (25,25) 清单外
        ET_CHECK(t, host5.SyncAfterEdit());
        ET_CHECK(t, host5.DirtyCells() == std::vector<CellCoord>({CellCoord{25, 25}}));
        ET_CHECK(t, host5.Save(&error));
        WorldIndex grown;
        ET_CHECK(t, WorldIndex::Load(indexPath, grown, &error));
        ET_CHECK(t, grown.CellCount() == 65);
        ET_CHECK(t, grown.Find(CellCoord{25, 25}) != nullptr);
        ET_CHECK(t, FileSystem::Exists(kTempDir + "/cells/c_25_25.gsc"));
        bool sorted = true;
        for (std::size_t i = 1; i < grown.cells.size(); ++i) {
            const CellCoord& prev = grown.cells[i - 1].coord;
            const CellCoord& cur = grown.cells[i].coord;
            if (cur.y < prev.y || (cur.y == prev.y && cur.x <= prev.x)) {
                sorted = false;
            }
        }
        ET_CHECK(t, sorted);
    }
    // 重开新世界：NewBox（cell 1,1）与 OutBox（cell 25,25）都在；不受影响的卡 cell 保持原样。
    {
        WorldIndex grown;
        ET_CHECK(t, WorldIndex::Load(indexPath, grown, &error));
        CellPackage pkg;
        ET_CHECK(t, ReadPackageFor(kTempDir, grown, CellCoord{1, 1}, pkg));
        ET_CHECK(t, EntityNamesInPackage(pkg).count("NewBox") == 1);
        CellPackage outPkg;
        ET_CHECK(t, ReadPackageFor(kTempDir, grown, CellCoord{25, 25}, outPkg));
        ET_CHECK(t, EntityNamesInPackage(outPkg).count("OutBox") == 1);
    }
    // ---- 编辑 5：标脏但最终没有实体、包内原也无 ENTITIES 段的中转 cell → 保存为空操作 ----
    {
        const CellCoord relay{3, 3};
        ET_CHECK(t, host5.DirtyCells().empty());
        const PackageMap beforeRelay = ReadAllPackages(kTempDir, index);
        host5.MarkDirty(relay);
        ET_CHECK(t, host5.IsDirty(relay));
        ET_CHECK(t, host5.Save(&error));
        const PackageMap afterRelay = ReadAllPackages(kTempDir, index);
        ET_CHECK(t, afterRelay == beforeRelay); // 空包逐字节不变
        ET_CHECK(t, !host5.IsDirty(relay));
    }
    CleanTempDir();
}

// ---- 4.3 整场重载（模拟结构撤销）后 OnSceneRebuilt 重挂 ------------------------------

void TestOnSceneRebuilt(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_models.scene", "rebuilt_test", kTempDir,
                                     &packStats, &error, false));
    const std::string indexPath = kTempDir + "/rebuilt_test.world";
    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(indexPath, index, &error));
    const PackageMap baseline = ReadAllPackages(kTempDir, index);

    CellCoord crateACell{};
    ET_CHECK(t, FindEntityCell(kTempDir, index, "Crate_A", crateACell));
    CellPackage beforePkg;
    ET_CHECK(t, ReadPackageFor(kTempDir, index, crateACell, beforePkg));
    const int cellEntityCount = static_cast<int>(EntityNamesInPackage(beforePkg).size());

    // 小环：锚点在原点时内容 3 个 cell 全在环内（半径 1 覆盖 x,y ∈ [-1,1]）。
    StreamConfig cfg;
    cfg.loadRadius = 1;
    cfg.unloadRadius = 1;
    cfg.unloadDelaySec = 0.0f;
    Scene scene("rebuilt");
    WorldHost host(cfg);
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 3.0f, 0.0f}));
    Entity* crateA = FindByName(scene, "Crate_A");
    ET_CHECK(t, crateA != nullptr);
    if (crateA == nullptr) {
        CleanTempDir();
        return;
    }
    const u64 crateAUid = crateA->uid;

    // 模拟结构撤销快照（带 _uid）：整场场景文本。
    const std::string snapshot = SceneSerializer::SaveToString(scene, true);
    ET_CHECK(t, !snapshot.empty());

    // 删除 Crate_A 并标脏（模拟用户结构编辑），再按快照整场重载（模拟撤销回原状）。
    scene.DestroyEntity(crateA->id);
    scene.FlushPendingDestroy();
    ET_CHECK(t, host.SyncAfterEdit());
    ET_CHECK(t, host.IsDirty(crateACell));
    ET_CHECK(t, host.IsCellPinned(crateACell));

    ET_CHECK(t, SceneSerializer::LoadFromString(scene, snapshot, &error));
    ET_CHECK(t, error.empty());
    scene.RefreshTransforms();
    // 显式重挂钩子（EditorActions::UndoAction 的调用顺序：先 SyncAfterEdit 标脏差异，再重挂）。
    host.OnSceneRebuilt();

    // 重挂后：cell 根恢复、实体认领、uid 保留、脏表与 pin 保留。
    std::size_t mountedCount = 0;
    for (const WorldHost::MountedCell& info : host.MountedCells()) {
        if (info.coord == crateACell) {
            mountedCount = info.entityCount;
        }
    }
    ET_CHECK(t, mountedCount == static_cast<std::size_t>(cellEntityCount + 1));
    Entity* crateA2 = FindByName(scene, "Crate_A");
    ET_CHECK(t, crateA2 != nullptr);
    if (crateA2 != nullptr) {
        ET_CHECK(t, crateA2->uid == crateAUid);
        const Transform* cur = crateA2->transform.GetParent();
        bool parentIsCellRoot = false;
        while (cur != nullptr) {
            const Entity* parentEntity = nullptr;
            scene.ForEachEntity([&](Entity& entity) {
                if (&entity.transform == cur) {
                    parentEntity = &entity;
                }
            });
            if (parentEntity != nullptr && parentEntity->tag == "world_cell") {
                parentIsCellRoot = true;
                break;
            }
            cur = cur->GetParent();
        }
        ET_CHECK(t, parentIsCellRoot);
    }
    ET_CHECK(t, host.IsDirty(crateACell));
    ET_CHECK(t, host.IsCellPinned(crateACell));

    // 保存：只重写脏 cell，重开与原始基线逐字节一致（撤销回原状）。
    ET_CHECK(t, host.Save(&error));
    ET_CHECK(t, host.DirtyCells().empty());
    {
        const PackageMap after = ReadAllPackages(kTempDir, index);
        int changed = 0;
        for (const auto& [coord, bytes] : after) {
            const auto it = baseline.find(coord);
            if (it == baseline.end() || it->second != bytes) {
                ++changed;
            }
        }
        ET_CHECK(t, changed == 0);
    }
    // 之后流送仍正常工作：锚点移到远处 → 非脏 cell 正常卸载。
    for (int i = 0; i < 300; ++i) {
        host.Update(glm::vec3{60.0f, 3.0f, 60.0f}, 1.0f / 30.0f);
    }
    ET_CHECK(t, host.Stats().totalUnmounted > 0);
    CleanTempDir();
}

// ---- 4.3 播放快照往返（冻结 + 重挂）--------------------------------------------------

void TestPlayRoundTrip(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_models.scene", "play_test", kTempDir,
                                     &packStats, &error, false));
    const std::string indexPath = kTempDir + "/play_test.world";
    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(indexPath, index, &error));
    CellCoord crateACell{};
    ET_CHECK(t, FindEntityCell(kTempDir, index, "Crate_A", crateACell));

    Scene scene("play");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 3.0f, 0.0f}));
    Entity* crateA = FindByName(scene, "Crate_A");
    ET_CHECK(t, crateA != nullptr);
    if (crateA == nullptr) {
        CleanTempDir();
        return;
    }
    const u64 crateAUid = crateA->uid;

    // 播放前先做一次未保存的编辑（仍在同一 cell 内，带脏 cell）。
    crateA->transform.SetLocalPosition(glm::vec3{-2.0f, 0.8f, 0.4f});
    (void)host.SyncAfterEdit();
    ET_CHECK(t, host.IsDirty(crateACell));
    const PackageMap beforePlayPackages = ReadAllPackages(kTempDir, index);

    Selection selection;
    UndoStack undo;
    PlayModeController play;
    ET_CHECK(t, play.Play(scene, selection, undo));
    host.SetFrozen(true); // 对应 EditorActions::PlayStart

    // 播放期模拟组件/物理把实体移走；冻结期内 Update 不得改场景/脏表/卸载。
    ET_CHECK(t, host.IsFrozen());
    Entity* crateAPlaying = FindByName(scene, "Crate_A");
    ET_CHECK(t, crateAPlaying != nullptr);
    if (crateAPlaying != nullptr) {
        crateAPlaying->transform.SetLocalPosition(glm::vec3{50.0f, 5.0f, 50.0f});
    }
    for (int i = 0; i < 30; ++i) {
        host.Update(glm::vec3{50.0f, 5.0f, 50.0f}, 1.0f / 60.0f);
    }
    ET_CHECK(t, host.DirtyCells() == std::vector<CellCoord>({crateACell}));
    ET_CHECK(t, host.Stats().totalUnmounted == 0); // 冻结期不卸载

    // 停止：整场重载回播放前快照 → 解冻 → OnSceneRebuilt 重挂。
    ET_CHECK(t, play.Stop(scene, nullptr, selection, undo));
    host.SetFrozen(false);
    host.OnSceneRebuilt();
    host.SyncSelectionPins(selection.All());

    ET_CHECK(t, host.IsFrozen() == false);
    ET_CHECK(t, host.IsDirty(crateACell)); // 播放前的未保存脏保留
    ET_CHECK(t, host.IsCellPinned(crateACell));
    Entity* crateAAfter = FindByName(scene, "Crate_A");
    ET_CHECK(t, crateAAfter != nullptr);
    if (crateAAfter != nullptr) {
        ET_CHECK(t, crateAAfter->uid == crateAUid);
        ET_CHECK(t, NearVec3(crateAAfter->transform.WorldPosition3D(),
                             glm::vec3{-2.0f, 0.8f, 0.4f}));
    }
    // 重挂后保存 → 重开得到播放前的编辑值，且只重写脏 cell。
    ET_CHECK(t, host.Save(&error));
    {
        const PackageMap afterPlayPackages = ReadAllPackages(kTempDir, index);
        int changed = 0;
        for (const auto& [coord, bytes] : afterPlayPackages) {
            const auto it = beforePlayPackages.find(coord);
            if (it == beforePlayPackages.end() || it->second != bytes) {
                ++changed;
                ET_CHECK(t, coord == crateACell);
            }
        }
        ET_CHECK(t, changed == 1);
    }
    Scene reopened("play_reopen");
    WorldHost host2;
    ET_CHECK(t, host2.Open(indexPath, reopened, nullptr));
    ET_CHECK(t, Settle(host2, glm::vec3{0.0f, 3.0f, 0.0f}));
    Entity* crateAReopened = FindByName(reopened, "Crate_A");
    ET_CHECK(t, crateAReopened != nullptr);
    if (crateAReopened != nullptr) {
        ET_CHECK(t, crateAReopened->uid == crateAUid);
        ET_CHECK(t, NearVec3(crateAReopened->transform.WorldPosition3D(),
                             glm::vec3{-2.0f, 0.8f, 0.4f}));
    }
    CleanTempDir();
}

// ---- 4.4 选中 pin 不误卸载 + 脏 cell 永不进卸载队列 ----------------------------------

void TestSelectionPinAndDirtyNoUnload(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_models.scene", "pin_test", kTempDir,
                                     &packStats, &error, false));
    const std::string indexPath = kTempDir + "/pin_test.world";
    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(indexPath, index, &error));

    // 小环：loadRadius=1 / unloadRadius=1 / 延迟 0，便于快速触发卸载。
    StreamConfig cfg;
    cfg.loadRadius = 1;
    cfg.unloadRadius = 1;
    cfg.unloadDelaySec = 0.0f;
    cfg.retryDelaySec = 0.1f;
    Scene scene("pin");
    WorldHost host(cfg);
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));

    // 先在偏移位置 (32,0,32)=cell(2,2) 建一个普通实体（新 cell 已存在清单内），再看 pin。
    const CellCoord farCell{2, 2};
    const glm::vec3 farAnchor{32.0f, 0.0f, 32.0f};
    ET_CHECK(t, Settle(host, farAnchor));
    ET_CHECK(t, host.Scheduler().StateOf(farCell) == CellState::Mounted);

    Entity& farEntity = scene.CreateEntity("FarProp");
    farEntity.transform.SetLocalPosition(glm::vec3{36.0f, 0.0f, 36.0f}); // cell (2,2)
    auto& mesh = farEntity.Add<MeshRenderer>();
    mesh.primitive = MeshRenderer::Primitive::Box;
    ET_CHECK(t, host.SyncAfterEdit());
    ET_CHECK(t, host.IsDirty(farCell));
    const EntityId farId = farEntity.id;

    // 1) 脏 cell 永不进卸载队列：锚点移到远处，持续更新多帧。
    const glm::vec3 awayAnchor{-32.0f, 0.0f, -32.0f};
    bool dirtyEverUnloading = false;
    for (int i = 0; i < 200; ++i) {
        host.Update(awayAnchor, 1.0f / 30.0f);
        if (host.Scheduler().StateOf(farCell) == CellState::Unloading) {
            dirtyEverUnloading = true;
        }
    }
    ET_CHECK(t, !dirtyEverUnloading);
    ET_CHECK(t, host.Scheduler().StateOf(farCell) == CellState::Mounted);
    ET_CHECK(t, host.IsCellPinned(farCell));
    ET_CHECK(t, host.Stats().totalUnmounted > 0); // 其他非脏 cell 正常卸载

    // 保存清脏 → 解除脏 pin；此时选中远 cell 实体，再移锚点，cell 仍不卸载。
    ET_CHECK(t, host.Save(&error));
    ET_CHECK(t, host.IsDirty(farCell) == false);
    ET_CHECK(t, host.IsCellPinned(farCell) == false);

    Entity* farProp = scene.Find(farId);
    ET_CHECK(t, farProp != nullptr);
    if (farProp != nullptr) {
        host.SyncSelectionPins({farId});
        ET_CHECK(t, host.IsCellPinned(farCell));
        ET_CHECK(t, host.IsDirty(farCell) == false); // 选中 pin 不标脏
        bool selectedUnloading = false;
        for (int i = 0; i < 200; ++i) {
            host.Update(glm::vec3{-80.0f, 0.0f, -80.0f}, 1.0f / 30.0f);
            if (host.Scheduler().StateOf(farCell) == CellState::Unloading) {
                selectedUnloading = true;
            }
        }
        ET_CHECK(t, !selectedUnloading);
        ET_CHECK(t, host.Scheduler().StateOf(farCell) == CellState::Mounted);

        // 取消选中（选别的 cell 的实体或无选中）→ pin 解除，超出卸载环后正常卸载。
        host.SyncSelectionPins({});
        ET_CHECK(t, host.IsCellPinned(farCell) == false);
        bool unloaded = false;
        for (int i = 0; i < 200 && !unloaded; ++i) {
            host.Update(glm::vec3{-80.0f, 0.0f, -80.0f}, 1.0f / 30.0f);
            unloaded = host.Scheduler().StateOf(farCell) == CellState::Unloaded;
        }
        ET_CHECK(t, unloaded);
    }
    CleanTempDir();
}

} // namespace

// ---- M16.5 编辑器设置：world 段往返与越界钳制 ------------------------------------

void TestSettingsWorldRoundTrip(TestContext& t) {
    CleanTempDir();
    (void)FileSystem::CreateDirectories(kTempDir);

    EditorSettings settings;
    settings.showWorld = true;
    settings.worldLoadRadius = 5;
    settings.worldUnloadRadius = 7;
    settings.worldUnloadDelaySec = 2.25f;
    settings.worldEntitiesPerFrame = 123;
    settings.worldGpuResourcesPerFrame = 45;
    settings.worldPackagesPerFrame = 12;
    const std::string path = kTempDir + "/settings_world.json";
    ET_CHECK(t, settings.Save(path));

    const EditorSettings loaded = EditorSettings::Load(path);
    ET_CHECK(t, loaded.showWorld);
    ET_CHECK(t, loaded.worldLoadRadius == 5);
    ET_CHECK(t, loaded.worldUnloadRadius == 7);
    ET_CHECK(t, std::abs(loaded.worldUnloadDelaySec - 2.25f) < 0.001f);
    ET_CHECK(t, loaded.worldEntitiesPerFrame == 123);
    ET_CHECK(t, loaded.worldGpuResourcesPerFrame == 45);
    ET_CHECK(t, loaded.worldPackagesPerFrame == 12);
    const gs::StreamConfig cfg = loaded.ToStreamConfig();
    ET_CHECK(t, cfg.loadRadius == 5 && cfg.unloadRadius == 7);
    ET_CHECK(t, cfg.unloadDelaySec > 2.24f && cfg.unloadDelaySec < 2.26f);
    ET_CHECK(t, cfg.budget.entitiesPerFrame == 123 && cfg.budget.gpuResourcesPerFrame == 45 &&
                    cfg.budget.packagesPerFrame == 12);

    // 越界钳制：load 99→16、unload 2 被抬到 ≥ load、delay -5→0、三预算 ≤0→1。
    const std::string badPath = kTempDir + "/settings_world_bad.json";
    ET_CHECK(t, FileSystem::WriteText(
                    badPath,
                    R"({"openPanels":{"world":true},"world":{"loadRadius":99,"unloadRadius":2,"unloadDelaySec":-5,"entitiesPerFrame":0,"gpuResourcesPerFrame":-3,"packagesPerFrame":0}})"));
    const EditorSettings bad = EditorSettings::Load(badPath);
    ET_CHECK(t, bad.showWorld);
    ET_CHECK(t, bad.worldLoadRadius == 16);
    ET_CHECK(t, bad.worldUnloadRadius == 16);
    ET_CHECK(t, bad.worldUnloadDelaySec == 0.0f);
    ET_CHECK(t, bad.worldEntitiesPerFrame == 1);
    ET_CHECK(t, bad.worldGpuResourcesPerFrame == 1);
    ET_CHECK(t, bad.worldPackagesPerFrame == 1);
    CleanTempDir();
}

// ---- M17.6 编辑器设置：terrain 段往返、越界钳制与 TerrainEdit 清洗一致 ----------------

void TestSettingsTerrainRoundTrip(TestContext& t) {
    CleanTempDir();
    (void)FileSystem::CreateDirectories(kTempDir);

    EditorSettings settings;
    settings.showTerrain = true;
    settings.terrainBrush = 4;
    settings.terrainRadius = 12.5f;
    settings.terrainStrength = 33.25f;
    settings.terrainFlattenHeight = -7.75f;
    settings.terrainFlattenUseSampledHeight = false;
    settings.terrainLayerIndex = 3;
    const std::string path = kTempDir + "/settings_terrain.json";
    ET_CHECK(t, settings.Save(path));

    const EditorSettings loaded = EditorSettings::Load(path);
    ET_CHECK(t, loaded.showTerrain);
    ET_CHECK(t, loaded.terrainBrush == 4);
    ET_CHECK(t, loaded.terrainRadius == 12.5f);
    ET_CHECK(t, loaded.terrainStrength == 33.25f);
    ET_CHECK(t, loaded.terrainFlattenHeight == -7.75f);
    ET_CHECK(t, loaded.terrainFlattenUseSampledHeight == false);
    ET_CHECK(t, loaded.terrainLayerIndex == 3);

    // 恢复链：加载结果写入 TerrainEditConfig 后经 SetConfig 清洗，与设置值一致。
    TerrainEditConfig cfg;
    cfg.brush = static_cast<BrushType>(loaded.terrainBrush);
    cfg.radius = loaded.terrainRadius;
    cfg.strength = loaded.terrainStrength;
    cfg.flattenHeight = loaded.terrainFlattenHeight;
    cfg.flattenUseSampledHeight = loaded.terrainFlattenUseSampledHeight;
    cfg.layerIndex = loaded.terrainLayerIndex;
    TerrainEdit edit;
    edit.SetConfig(cfg);
    const TerrainEditConfig& applied = edit.Config();
    ET_CHECK(t, applied.brush == BrushType::PaintLayer);
    ET_CHECK(t, applied.radius == 12.5f);
    ET_CHECK(t, applied.strength == 33.25f);
    ET_CHECK(t, applied.flattenHeight == -7.75f);
    ET_CHECK(t, applied.flattenUseSampledHeight == false);
    ET_CHECK(t, applied.layerIndex == 3);

    // 越界钳制：brush 99→0、layer -5→0、radius 999→32、strength 0→0.05、flatten 保持有限值。
    const std::string badPath = kTempDir + "/settings_terrain_bad.json";
    ET_CHECK(t, FileSystem::WriteText(
                    badPath,
                    R"({"openPanels":{"terrain":true},"terrain":{"brush":99,"radius":999,"strength":0,"flattenHeight":123.5,"flattenUseSampledHeight":false,"layerIndex":-5}})"));
    const EditorSettings bad = EditorSettings::Load(badPath);
    ET_CHECK(t, bad.showTerrain);
    ET_CHECK(t, bad.terrainBrush == 0);
    ET_CHECK(t, bad.terrainLayerIndex == 0);
    ET_CHECK(t, bad.terrainRadius == 32.0f);
    ET_CHECK(t, bad.terrainStrength == 0.05f);
    ET_CHECK(t, bad.terrainFlattenHeight == 123.5f);
    ET_CHECK(t, bad.terrainFlattenUseSampledHeight == false);

    // 再次越界方向：brush -1→0、layer 9→3、radius 0→0.25、strength 999→100。
    const std::string clampPath = kTempDir + "/settings_terrain_clamp.json";
    ET_CHECK(t, FileSystem::WriteText(
                    clampPath,
                    R"({"terrain":{"brush":-1,"radius":0,"strength":999,"flattenUseSampledHeight":true,"layerIndex":9}})"));
    const EditorSettings clamp = EditorSettings::Load(clampPath);
    ET_CHECK(t, clamp.terrainBrush == 0);
    ET_CHECK(t, clamp.terrainLayerIndex == 3);
    ET_CHECK(t, clamp.terrainRadius == 0.25f);
    ET_CHECK(t, clamp.terrainStrength == 100.0f);
    ET_CHECK(t, clamp.terrainFlattenUseSampledHeight == true);

    // 默认值：缺 terrain 段时与 TerrainEditConfig 默认一致。
    const EditorSettings defaults;
    ET_CHECK(t, defaults.terrainBrush == 0 && defaults.terrainRadius == 4.0f &&
                    defaults.terrainStrength == 4.0f && defaults.terrainFlattenHeight == 0.0f &&
                    defaults.terrainFlattenUseSampledHeight && defaults.terrainLayerIndex == 0);
    CleanTempDir();
}

// ---- M16.5 中文路径世界往返：打包 → 短名解析 → 打开 → 编辑保存 → 重开 --------------

void RemoveWorldTree(const std::string& dir, const std::string& worldName) {
    const std::string cells = dir + "/cells";
    if (const auto entries = FileSystem::ListDirectory(cells)) {
        for (const FileSystem::DirEntry& entry : *entries) {
            if (!entry.isDirectory) {
                (void)FileSystem::RemoveFile(cells + "/" + entry.name);
            }
        }
    }
    (void)FileSystem::RemoveFile(dir + "/" + worldName + ".world");
    (void)FileSystem::RemoveEmptyDirectory(cells);
    (void)FileSystem::RemoveEmptyDirectory(dir);
}

void TestChinesePathWorldRoundTrip(TestContext& t) {
    const auto rootOpt = AssetPaths::AssetsRoot();
    ET_CHECK(t, rootOpt.has_value() && !rootOpt->empty());
    if (!rootOpt || rootOpt->empty()) {
        return;
    }
    const std::string worldName = "中文世界自测";
    const std::string dir = *rootOpt + "/worlds/" + worldName;
    RemoveWorldTree(dir, worldName); // 清掉上次异常残留

    Scene scene("中文场景");
    Entity& box = scene.CreateEntity("中文箱");
    box.transform.SetLocalPosition(glm::vec3{1.0f, 0.0f, 2.0f});
    WorldPackStats stats;
    std::string error;
    ET_CHECK(t, PackSceneToWorld(scene, worldName, dir, &stats, &error, false));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, stats.cells == 64);
    ET_CHECK(t, stats.entities == 1);
    ET_CHECK(t, stats.entityCells == 1);

    // 短名 / 带扩展名 / 目录名 / 绝对路径 四种写法都解析到同一中文路径。
    const std::string resolved = ResolveWorldPath(worldName, &error);
    ET_CHECK(t, !resolved.empty());
    ET_CHECK(t, resolved.find("worlds/" + worldName + "/" + worldName + ".world") !=
                    std::string::npos);
    ET_CHECK(t, ResolveWorldPath(worldName + ".world", &error) == resolved);
    ET_CHECK(t, ResolveWorldPath("worlds/" + worldName, &error) == resolved);
    ET_CHECK(t, ResolveWorldPath(resolved, &error) == resolved);
    bool listed = false;
    for (const std::string& item : ListWorlds()) {
        if (item == "worlds/" + worldName + "/" + worldName + ".world") {
            listed = true;
        }
    }
    ET_CHECK(t, listed);

    {
        Scene editScene("edit");
        WorldHost host;
        ET_CHECK(t, host.Open(resolved, editScene, nullptr));
        ET_CHECK(t, Settle(host, glm::vec3{1.0f, 0.0f, 2.0f}));
        Entity* edited = FindByName(editScene, "中文箱");
        ET_CHECK(t, edited != nullptr);
        if (edited != nullptr) {
            edited->transform.SetLocalPosition(glm::vec3{5.0f, 0.0f, 5.0f}); // 同 cell (0,0) 内移动
            ET_CHECK(t, host.SyncAfterEdit());
            ET_CHECK(t, host.DirtyCells() == std::vector<CellCoord>({CellCoord{0, 0}}));
            ET_CHECK(t, host.Save(&error));
            ET_CHECK(t, error.empty());
            ET_CHECK(t, host.DirtyCells().empty());
        }
    }
    {
        Scene reopened("reopen");
        WorldHost host;
        ET_CHECK(t, host.Open(resolved, reopened, nullptr));
        ET_CHECK(t, Settle(host, glm::vec3{5.0f, 0.0f, 5.0f}));
        reopened.RefreshTransforms();
        Entity* again = FindByName(reopened, "中文箱");
        ET_CHECK(t, again != nullptr);
        if (again != nullptr) {
            ET_CHECK(t, NearVec3(again->transform.WorldPosition3D(), glm::vec3{5.0f, 0.0f, 5.0f}));
        }
    }

    RemoveWorldTree(dir, worldName);
    ET_CHECK(t, !FileSystem::Exists(dir));
}

// ---- M16.5 运行中调参：SetConfig 实时生效 + 钳制 ----------------------------------

void TestWorldStreamConfigLive(TestContext& t) {
    CleanTempDir();
    std::string error;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_models.scene", "live_test", kTempDir, nullptr,
                                     &error, false));
    const std::string indexPath = kTempDir + "/live_test.world";

    StreamConfig config;
    config.loadRadius = 1;
    config.unloadRadius = 2;
    config.unloadDelaySec = 0.5f;
    config.budget.entitiesPerFrame = 64;
    config.budget.gpuResourcesPerFrame = 16;
    config.budget.packagesPerFrame = 8;

    Scene scene("live");
    WorldHost host(config);
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, host.Config().loadRadius == 1 && host.Config().unloadRadius == 2);

    // 锚点 cell (0,0)：环 1 → 3×3 = 9 cell。
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, host.Stats().stateCounts[static_cast<int>(CellState::Mounted)] == 9);

    // 面板操作等价：改环 2/3 → 5×5 = 25 cell（实时生效，无需重开世界）。
    StreamConfig bigger = config;
    bigger.loadRadius = 2;
    bigger.unloadRadius = 3;
    host.SetConfig(bigger);
    ET_CHECK(t, host.Config().loadRadius == 2 && host.Config().unloadRadius == 3);
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, host.Stats().stateCounts[static_cast<int>(CellState::Mounted)] == 25);

    // 缩回 1/1 且延迟 0 → 迟滞带消失，超环 cell 卸载回 9。
    StreamConfig smaller = config;
    smaller.loadRadius = 1;
    smaller.unloadRadius = 1;
    smaller.unloadDelaySec = 0.0f;
    host.SetConfig(smaller);
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, host.Stats().stateCounts[static_cast<int>(CellState::Mounted)] == 9);

    // 钳制：unload < load 被抬到 = load；预算 0 → 1。
    StreamConfig invalid;
    invalid.loadRadius = 5;
    invalid.unloadRadius = 1;
    invalid.budget.entitiesPerFrame = 0;
    invalid.budget.gpuResourcesPerFrame = 0;
    invalid.budget.packagesPerFrame = 0;
    host.SetConfig(invalid);
    ET_CHECK(t, host.Config().loadRadius == 5);
    ET_CHECK(t, host.Config().unloadRadius == 5);
    ET_CHECK(t, host.Config().budget.entitiesPerFrame == 1);
    ET_CHECK(t, host.Config().budget.gpuResourcesPerFrame == 1);
    ET_CHECK(t, host.Config().budget.packagesPerFrame == 1);
    CleanTempDir();
}

// ---- M16.5 prof world 报告：与调度器统计一致 --------------------------------------

bool ContainsText(const std::vector<std::string>& lines, const std::string& needle) {
    for (const std::string& line : lines) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void TestWorldReportConsistency(TestContext& t) {
    CleanTempDir();
    std::string error;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_models.scene", "report_test", kTempDir, nullptr,
                                     &error, false));
    const std::string indexPath = kTempDir + "/report_test.world";

    Scene scene("report");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));

    // 默认 3/4 环、锚点 (0,0,0)：8×8 网格内 7×7 = 49 cell 挂载。
    const std::vector<std::string> report = FormatWorldStreamReport(host);
    ET_CHECK(t, report.size() == 4);
    ET_CHECK(t, ContainsText(report, "运行中"));
    ET_CHECK(t, ContainsText(report, "配置 环 3/4 延迟 1.50s 预算 实体 256/GPU 64/包 8"));
    ET_CHECK(t, ContainsText(report, "锚点 cell (0,0)"));
    ET_CHECK(t, ContainsText(report, "cell 64: 未加载 15 | 读包 0 | 已解码 0 | 挂载中 0 | 已挂载 49 | 卸载中 0 | 常驻 0 | 脏 0"));

    // 标脏一个 cell → 报告里的 常驻/脏 同步变化；冻结后显示「已冻结」。
    host.MarkDirty(CellCoord{0, 0});
    host.SetFrozen(true);
    const std::vector<std::string> dirtyReport = FormatWorldStreamReport(host);
    ET_CHECK(t, ContainsText(dirtyReport, "| 常驻 1 | 脏 1"));
    ET_CHECK(t, ContainsText(dirtyReport, "已冻结"));

    // 改配置后报告首行即时反映（与 host.Config() 同源）。
    host.SetFrozen(false);
    StreamConfig cfg;
    cfg.loadRadius = 1;
    cfg.unloadRadius = 2;
    cfg.unloadDelaySec = 0.25f;
    cfg.budget.entitiesPerFrame = 32;
    cfg.budget.gpuResourcesPerFrame = 8;
    cfg.budget.packagesPerFrame = 4;
    host.SetConfig(cfg);
    const std::vector<std::string> cfgReport = FormatWorldStreamReport(host);
    ET_CHECK(t, ContainsText(cfgReport, "配置 环 1/2 延迟 0.25s 预算 实体 32/GPU 8/包 4"));
    // 报告里的挂载数与调度器 Stats 完全一致。
    ET_CHECK(t, ContainsText(cfgReport, std::format("已挂载 {} |", host.Stats().stateCounts[4])));
    CleanTempDir();
}


// ---- M17.1 地形数据 v2：旧 v1 包只读兼容迁移 ----------------------------------------

void TestTerrainV1PackageCompat(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats stats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_lighting.scene", "terrain_compat", kTempDir,
                                     &stats, &error, true));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, stats.cells == 64);
    ET_CHECK(t, stats.terrainCells == 16);
    const std::string indexPath = kTempDir + "/terrain_compat.world";
    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(indexPath, index, &error));

    const CellCoord v1Cell{0, 0};
    const WorldCellEntry* entry = index.Find(v1Cell);
    ET_CHECK(t, entry != nullptr);
    const std::vector<TerrainPatchCell> patches = SplitTerrainFixtureIntoPatches();
    const TerrainPatchCell* v1Patch = nullptr;
    for (const TerrainPatchCell& candidate : patches) {
        if (candidate.coord == v1Cell) {
            v1Patch = &candidate;
        }
    }
    ET_CHECK(t, v1Patch != nullptr);
    if (entry == nullptr || v1Patch == nullptr) {
        CleanTempDir();
        return;
    }
    const std::vector<u8> v1Bytes = EncodeTerrainPatch(v1Patch->patch);
    ET_CHECK(t, !v1Bytes.empty());
    CellPackage pkg;
    ET_CHECK(t, ReadPackageFor(kTempDir, index, v1Cell, pkg));
    ET_CHECK(t, pkg.Find(CellSegmentType::Terrain) != nullptr);
    pkg.SetSegment(CellSegmentType::Terrain, v1Bytes);
    const std::vector<u8> encoded = pkg.Encode();
    ET_CHECK(t, !encoded.empty());
    ET_CHECK(t, FileSystem::WriteText(
                     kTempDir + "/" + entry->package,
                     std::string(encoded.begin(), encoded.end())));

    Scene scene("terrain_compat");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 3.0f, 0.0f}));

    const TerrainTileData* migrated = host.TerrainOf(v1Cell);
    ET_CHECK(t, migrated != nullptr);
    if (migrated != nullptr) {
        ET_CHECK(t, migrated->cell == v1Cell);
        ET_CHECK(t, migrated->layerCount == 1);
        ET_CHECK(t, migrated->layers[0].texturePath == v1Patch->patch.material.texturePath);
        ET_CHECK(t, migrated->layers[0].uvScale == 8.0f);
        ET_CHECK(t, migrated->receiveLight == v1Patch->patch.material.receiveLight);
        bool weightsOk = true;
        for (usize v = 0; v < kTerrainTileVertices; ++v) {
            for (int layer = 0; layer < 4; ++layer) {
                const u8 w = migrated->weights[v * 4u + static_cast<usize>(layer)];
                if ((layer == 0 && w != 255) || (layer > 0 && w != 0)) {
                    weightsOk = false;
                }
            }
        }
        ET_CHECK(t, weightsOk);
        float h = 0.0f;
        ET_CHECK(t, migrated->SampleHeight(8.0f, 8.0f, h));
        ET_CHECK(t, std::abs(h - TerrainHeight(8.0f, 8.0f)) <= 0.2f);
    }
    ET_CHECK(t, FindByName(scene, "terrain_0_0") != nullptr);

    const CellCoord v2Cell{1, 1};
    const TerrainTileData* v2Tile = host.TerrainOf(v2Cell);
    ET_CHECK(t, v2Tile != nullptr);
    if (v2Tile != nullptr) {
        ET_CHECK(t, v2Tile->cell == v2Cell);
        ET_CHECK(t, v2Tile->layerCount == 1);
        ET_CHECK(t, v2Tile->layers[0].uvScale == 8.0f);
        ET_CHECK(t, SameFloatBits(v2Tile->heights[0], TerrainHeight(16.0f, 16.0f)));
        float h = 0.0f;
        ET_CHECK(t, v2Tile->SampleHeight(20.0f, 20.0f, h));
        ET_CHECK(t, std::abs(h - TerrainHeight(20.0f, 20.0f)) <= 0.2f);
    }
    CleanTempDir();
}

// ---- M17.1 地形 tile 独立脏表 + Save 分段重写 + 整场重挂携带 ---------------------------

void TestTerrainDirtySave(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats stats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_lighting.scene", "terrain_save", kTempDir,
                                     &stats, &error, true));
    ET_CHECK(t, error.empty());
    const std::string indexPath = kTempDir + "/terrain_save.world";
    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(indexPath, index, &error));
    const PackageMap baseline = ReadAllPackages(kTempDir, index);

    Scene scene("terrain_save");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 3.0f, 0.0f}));
    const CellCoord cell{0, 0};
    const TerrainTileData* origPtr = host.TerrainOf(cell);
    ET_CHECK(t, origPtr != nullptr);
    if (origPtr == nullptr) {
        CleanTempDir();
        return;
    }
    const TerrainTileData original = *origPtr;
    ET_CHECK(t, !host.IsTerrainDirty(cell));
    CellPackage beforePkg;
    ET_CHECK(t, ReadPackageFor(kTempDir, index, cell, beforePkg));

    // ---- 1. 仅地形脏：只重写 TERRAIN，ENTITIES 与其他包逐字节不变 ----
    TerrainTileData modified = original;
    modified.heights[8 * kTerrainTileGrid + 8] += 1.5f;
    modified.tint = glm::vec4{0.1f, 0.2f, 0.3f, 1.0f};
    modified.receiveLight = false;
    modified.layers[0].texturePath = "textures/terrain/edited.png";
    modified.layers[0].uvScale = 4.0f;
    {
        TerrainTileData wrongCell = modified;
        wrongCell.cell = CellCoord{1, 1};
        ET_CHECK(t, !host.SetTerrainTile(cell, wrongCell));
        ET_CHECK(t, host.TerrainOf(cell) != nullptr && *host.TerrainOf(cell) == original);
    }
    ET_CHECK(t, host.SetTerrainTile(cell, modified));
    ET_CHECK(t, host.IsTerrainDirty(cell));
    ET_CHECK(t, host.IsCellPinned(cell));
    ET_CHECK(t, host.DirtyCells().empty());
    ET_CHECK(t, host.TerrainDirtyCells() == std::vector<CellCoord>({cell}));
    const TerrainTileData* resident = host.TerrainOf(cell);
    ET_CHECK(t, resident != nullptr && *resident == modified);
    Entity* terrainEntity = FindByName(scene, "terrain_0_0");
    ET_CHECK(t, terrainEntity != nullptr);
    ET_CHECK(t, RendererMatchesTile(terrainEntity, modified));

    ET_CHECK(t, host.Save(&error));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, host.TerrainDirtyCells().empty());
    ET_CHECK(t, !host.IsCellPinned(cell));
    {
        const PackageMap after = ReadAllPackages(kTempDir, index);
        int changed = 0;
        for (const auto& [coord, bytes] : after) {
            const auto it = baseline.find(coord);
            if (it == baseline.end() || it->second != bytes) {
                ++changed;
                ET_CHECK(t, coord == cell);
            }
        }
        ET_CHECK(t, changed == 1);
        CellPackage afterPkg;
        ET_CHECK(t, ReadPackageFor(kTempDir, index, cell, afterPkg));
        const CellSegment* entBefore = beforePkg.Find(CellSegmentType::Entities);
        const CellSegment* entAfter = afterPkg.Find(CellSegmentType::Entities);
        ET_CHECK(t, (entBefore == nullptr) == (entAfter == nullptr));
        if (entBefore != nullptr && entAfter != nullptr) {
            ET_CHECK(t, entBefore->payload == entAfter->payload); // 实体段逐字节保留
        }
        const CellSegment* terrainSeg = afterPkg.Find(CellSegmentType::Terrain);
        ET_CHECK(t, terrainSeg != nullptr);
        if (terrainSeg != nullptr) {
            TerrainTileData decoded;
            std::string decErr;
            ET_CHECK(t, DecodeTerrainTile(terrainSeg->payload, decoded, &decErr));
            ET_CHECK(t, decErr.empty());
            ET_CHECK(t, decoded == modified);
        }
    }

    // 重开：修改后的 tile 与渲染器字段持久化。
    Scene scene2("terrain_save2");
    WorldHost host2;
    ET_CHECK(t, host2.Open(indexPath, scene2, nullptr));
    ET_CHECK(t, Settle(host2, glm::vec3{0.0f, 3.0f, 0.0f}));
    const TerrainTileData* reloaded = host2.TerrainOf(cell);
    ET_CHECK(t, reloaded != nullptr && *reloaded == modified);
    ET_CHECK(t, RendererMatchesTile(FindByName(scene2, "terrain_0_0"), modified));

    // ---- 2. 同 cell 仅实体脏：TERRAIN payload 逐字节保留，仅 ENTITIES 变化 ----
    {
        const PackageMap beforeEntity = ReadAllPackages(kTempDir, index);
        CellPackage pkgBeforeEntity;
        ET_CHECK(t, ReadPackageFor(kTempDir, index, cell, pkgBeforeEntity));
        Entity& marker = scene2.CreateEntity("TerrainMarker");
        marker.transform.SetLocalPosition(glm::vec3{4.0f, 0.0f, 4.0f});
        ET_CHECK(t, host2.SyncAfterEdit());
        ET_CHECK(t, host2.IsDirty(cell));
        ET_CHECK(t, !host2.IsTerrainDirty(cell));
        ET_CHECK(t, host2.Save(&error));
        ET_CHECK(t, error.empty());
        const PackageMap afterEntity = ReadAllPackages(kTempDir, index);
        int changed = 0;
        for (const auto& [coord, bytes] : afterEntity) {
            const auto it = beforeEntity.find(coord);
            if (it == beforeEntity.end() || it->second != bytes) {
                ++changed;
                ET_CHECK(t, coord == cell);
            }
        }
        ET_CHECK(t, changed == 1);
        CellPackage pkgAfterEntity;
        ET_CHECK(t, ReadPackageFor(kTempDir, index, cell, pkgAfterEntity));
        const CellSegment* beforeTerrain = pkgBeforeEntity.Find(CellSegmentType::Terrain);
        const CellSegment* afterTerrain = pkgAfterEntity.Find(CellSegmentType::Terrain);
        ET_CHECK(t, beforeTerrain != nullptr && afterTerrain != nullptr);
        if (beforeTerrain != nullptr && afterTerrain != nullptr) {
            ET_CHECK(t, beforeTerrain->payload == afterTerrain->payload);
        }
        ET_CHECK(t, EntityNamesInPackage(pkgAfterEntity).count("TerrainMarker") == 1);
    }

    // ---- 3. 同 cell 实体 + 地形都脏：两个段都重写 ----
    {
        const PackageMap beforeBoth = ReadAllPackages(kTempDir, index);
        CellPackage pkgBeforeBoth;
        ET_CHECK(t, ReadPackageFor(kTempDir, index, cell, pkgBeforeBoth));
        TerrainTileData modified2 = modified;
        modified2.heights[10 * kTerrainTileGrid + 10] -= 0.75f;
        ET_CHECK(t, host2.SetTerrainTile(cell, modified2));
        Entity& marker2 = scene2.CreateEntity("TerrainMarker2");
        marker2.transform.SetLocalPosition(glm::vec3{5.0f, 0.0f, 5.0f});
        ET_CHECK(t, host2.SyncAfterEdit());
        ET_CHECK(t, host2.IsDirty(cell));
        ET_CHECK(t, host2.IsTerrainDirty(cell));
        ET_CHECK(t, host2.DirtyCells() == std::vector<CellCoord>({cell}));
        ET_CHECK(t, host2.TerrainDirtyCells() == std::vector<CellCoord>({cell}));
        ET_CHECK(t, host2.Save(&error));
        ET_CHECK(t, error.empty());
        ET_CHECK(t, host2.DirtyCells().empty());
        ET_CHECK(t, host2.TerrainDirtyCells().empty());
        const PackageMap afterBoth = ReadAllPackages(kTempDir, index);
        int changed = 0;
        for (const auto& [coord, bytes] : afterBoth) {
            const auto it = beforeBoth.find(coord);
            if (it == beforeBoth.end() || it->second != bytes) {
                ++changed;
                ET_CHECK(t, coord == cell);
            }
        }
        ET_CHECK(t, changed == 1);
        CellPackage pkgAfterBoth;
        ET_CHECK(t, ReadPackageFor(kTempDir, index, cell, pkgAfterBoth));
        const CellSegment* terrainSeg = pkgAfterBoth.Find(CellSegmentType::Terrain);
        ET_CHECK(t, terrainSeg != nullptr);
        if (terrainSeg != nullptr) {
            TerrainTileData decoded;
            std::string decErr;
            ET_CHECK(t, DecodeTerrainTile(terrainSeg->payload, decoded, &decErr));
            ET_CHECK(t, decErr.empty());
            ET_CHECK(t, decoded == modified2);
        }
        const std::set<std::string> names = EntityNamesInPackage(pkgAfterBoth);
        ET_CHECK(t, names.count("TerrainMarker") == 1);
        ET_CHECK(t, names.count("TerrainMarker2") == 1);
        ET_CHECK(t, pkgAfterBoth.Find(CellSegmentType::Entities) != nullptr);
    }

    // ---- 4. 整场重挂携带未保存地形 tile + 地形脏/pin 保留，随后 Save 持久化 ----
    const CellCoord cell2 = cell;
    const PackageMap beforeRebuild = ReadAllPackages(kTempDir, index);
    const std::string snapshot = SceneSerializer::SaveToString(scene2, true);
    ET_CHECK(t, !snapshot.empty());
    TerrainTileData modified3 = modified;
    modified3.heights[10 * kTerrainTileGrid + 10] -= 0.75f;
    modified3.heights[4 * kTerrainTileGrid + 4] += 0.5f;
    modified3.tint = glm::vec4{0.5f, 0.25f, 0.125f, 1.0f};
    ET_CHECK(t, host2.SetTerrainTile(cell2, modified3));
    ET_CHECK(t, host2.IsTerrainDirty(cell2));
    ET_CHECK(t, host2.IsCellPinned(cell2));
    ET_CHECK(t, SceneSerializer::LoadFromString(scene2, snapshot, &error));
    ET_CHECK(t, error.empty());
    scene2.RefreshTransforms();
    host2.OnSceneRebuilt();
    const TerrainTileData* carried = host2.TerrainOf(cell2);
    ET_CHECK(t, carried != nullptr && *carried == modified3);
    ET_CHECK(t, host2.IsTerrainDirty(cell2));
    ET_CHECK(t, host2.IsCellPinned(cell2));
    ET_CHECK(t, RendererMatchesTile(FindByName(scene2, "terrain_0_0"), modified3));
    ET_CHECK(t, host2.Save(&error));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, host2.TerrainDirtyCells().empty());
    {
        const PackageMap afterRebuild = ReadAllPackages(kTempDir, index);
        int changed = 0;
        for (const auto& [coord, bytes] : afterRebuild) {
            const auto it = beforeRebuild.find(coord);
            if (it == beforeRebuild.end() || it->second != bytes) {
                ++changed;
                ET_CHECK(t, coord == cell2);
            }
        }
        ET_CHECK(t, changed == 1);
        CellPackage pkgAfterRebuild;
        ET_CHECK(t, ReadPackageFor(kTempDir, index, cell2, pkgAfterRebuild));
        const CellSegment* terrainSeg = pkgAfterRebuild.Find(CellSegmentType::Terrain);
        ET_CHECK(t, terrainSeg != nullptr);
        if (terrainSeg != nullptr) {
            TerrainTileData decoded;
            std::string decErr;
            ET_CHECK(t, DecodeTerrainTile(terrainSeg->payload, decoded, &decErr));
            ET_CHECK(t, decErr.empty());
            ET_CHECK(t, decoded == modified3);
        }
        const std::set<std::string> names = EntityNamesInPackage(pkgAfterRebuild);
        ET_CHECK(t, names.count("TerrainMarker") == 1);
        ET_CHECK(t, names.count("TerrainMarker2") == 1);
    }
    CleanTempDir();
}

// ---- M17.2 地形 LOD 运行态：后台重建 → 预算内替换 / 强制 LOD0 / 统计 / 失效 ----

void TestTerrainSystemLod(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_lighting.scene", "terrain_lod", kTempDir,
                                     &packStats, &error, true));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, packStats.cells == 64);
    ET_CHECK(t, packStats.terrainCells == 16);
    const std::string indexPath = kTempDir + "/terrain_lod.world";
    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(indexPath, index, &error));

    Scene scene("terrain_lod");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, host.TerrainCells().size() == 16u);

    TerrainSystem terrain;
    ET_CHECK(t, !terrain.IsBound());
    terrain.Bind(host, scene, nullptr);
    ET_CHECK(t, terrain.IsBound());

    // 基础查询：TerrainEntityOf / SampleHeight。
    const CellCoord centerCell{0, 0};
    const EntityId terrainEntity = terrain.TerrainEntityOf(centerCell);
    ET_CHECK(t, !terrainEntity.IsNull());
    ET_CHECK(t, terrainEntity == host.TerrainEntityOf(centerCell));
    ET_CHECK(t, scene.Find(terrainEntity) != nullptr);
    const TerrainTileData* centerTile = host.TerrainOf(centerCell);
    ET_CHECK(t, centerTile != nullptr);
    if (centerTile != nullptr) {
        float expectedHeight = 0.0f;
        float sampled = 0.0f;
        const float sampleX = CellOrigin(centerCell).x + 8.0f;
        const float sampleZ = CellOrigin(centerCell).z + 8.0f;
        ET_CHECK(t, centerTile->SampleHeight(sampleX, sampleZ, expectedHeight));
        ET_CHECK(t, terrain.SampleHeight(sampleX, sampleZ, sampled));
        ET_CHECK(t, SameFloatBits(sampled, expectedHeight));
    }
    float outsideSentinel = 123.0f;
    ET_CHECK(t, !terrain.SampleHeight(1000.0f, 1000.0f, outsideSentinel));
    ET_CHECK(t, outsideSentinel == 123.0f);

    // 1) 初始更新：16 tile 全部提交后台重建（宿主初始网格为无 skirt LOD0）。
    const glm::vec3 cornerPos{26.0f, 16.0f, 26.0f}; // cell (1,1)
    TerrainLodConfig cfg; // 默认 lod0MaxRing=1 lod1MaxRing=3 maxUploadsPerFrame=2
    terrain.SetConfig(cfg);
    terrain.Update(1.0f / 60.0f, cornerPos);
    {
        const TerrainSystem::TerrainStats& s = terrain.Stats();
        ET_CHECK(t, s.residentTiles == 16);
        ET_CHECK(t, s.pendingRebuilds == 16);
        ET_CHECK(t, s.inFlightRebuilds == 16);
        ET_CHECK(t, s.submittedRebuilds == 16u);
        ET_CHECK(t, s.completedRebuilds == 0u);
        ET_CHECK(t, s.staleDrops == 0u);
        ET_CHECK(t, !terrain.IsSettled());
    }

    // 2) 预算内替换：worker 全部完成后，每帧最多替换 maxUploadsPerFrame=2 个。
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    terrain.Update(1.0f / 60.0f, cornerPos);
    {
        const TerrainSystem::TerrainStats& s = terrain.Stats();
        ET_CHECK(t, s.completedRebuilds == 2u);
        ET_CHECK(t, s.pendingRebuilds == 14);
        ET_CHECK(t, s.inFlightRebuilds == 14);
        const std::size_t restVertices = s.totalVertices - 14u * 289u;
        // 已替换的两块可能为 LOD1(81 或 90，较粗方带级差边 skirt) 或 LOD0(289，较细方无 skirt)，
        // 取决于后台完成顺序。
        const std::size_t appliedSets[] = {81u, 90u, 289u};
        bool restOk = false;
        for (const std::size_t a : appliedSets) {
            for (const std::size_t b : appliedSets) {
                restOk = restOk || restVertices == a + b;
            }
        }
        ET_CHECK(t, restOk);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    terrain.Update(1.0f / 60.0f, cornerPos);
    ET_CHECK(t, terrain.Stats().completedRebuilds == 4u); // 下一帧再替换 2 个
    ET_CHECK(t, SettleTerrain(terrain, cornerPos));
    {
        const TerrainSystem::TerrainStats& s = terrain.Stats();
        ET_CHECK(t, s.residentTiles == 16);
        ET_CHECK(t, s.lodCounts[0] == 4 && s.lodCounts[1] == 12 && s.lodCounts[2] == 0);
        ET_CHECK(t, s.ringTileCounts.size() == 4 && s.ringTileCounts.at(0) == 1 &&
                       s.ringTileCounts.at(1) == 3 && s.ringTileCounts.at(2) == 5 &&
                       s.ringTileCounts.at(3) == 7);
        // 仅级差边带 skirt，且只由较粗一方（LOD1）生成：4 条 LOD1 级差边(×9)；
        // LOD0 作为较细一方不生成裙边（避免相邻 tile 共面双裙边 overdraw/z-fighting）。
        ET_CHECK(t, s.totalVertices == 4u * 289u + 12u * 81u + 4u * 9u);
        ET_CHECK(t, s.totalIndices == 4u * 1536u + 12u * 384u + 4u * 48u);
        ET_CHECK(t, s.totalVertices == 2164u && s.totalIndices == 10944u);
        ET_CHECK(t, s.completedRebuilds == 16u && s.submittedRebuilds == 16u);
        ET_CHECK(t, s.pendingRebuilds == 0 && s.inFlightRebuilds == 0 && s.staleDrops == 0u);
        ET_CHECK(t, s.anchorCell == CellCoord{1, 1});
        const std::size_t allLod0Vertices = 16u * 289u; // 全 LOD0 无级差 → 无 skirt，与 M17.1 一致
        ET_CHECK(t, s.totalVertices * 2u <= allLod0Vertices);
        ET_CHECK(t, allLod0Vertices == 4624u);
        ET_CHECK(t, host.TerrainDirtyCells().empty()); // 网格替换不标地形脏
        std::printf(
            "[WorldEditSelfTest] TerrainSystem LOD corner(1,1): tiles=%d lod=%d/%d/%d "
            "ring 0:%d 1:%d 2:%d 3:%d verts=%zu→%zu (-%.1f%%)\n",
            s.residentTiles, s.lodCounts[0], s.lodCounts[1], s.lodCounts[2],
            s.ringTileCounts.at(0), s.ringTileCounts.at(1), s.ringTileCounts.at(2),
            s.ringTileCounts.at(3), allLod0Vertices, s.totalVertices,
            100.0 * static_cast<double>(allLod0Vertices - s.totalVertices) /
                static_cast<double>(allLod0Vertices));
    }
    // prof world 报告追加地形 LOD 行（单参数调用仍保持 4 行兼容）。
    {
        ET_CHECK(t, FormatWorldStreamReport(host).size() == 4u);
        const std::vector<std::string> report = FormatWorldStreamReport(host, &terrain);
        ET_CHECK(t, report.size() == 5u);
        ET_CHECK(t, ContainsText(report,
                                 "地形LOD: 网格 16 | LOD 4|12|0 | 顶点 2164 索引 10944 | "
                                 "在途重建 0 待重建 0 | 累计替换 16 丢弃 0 | 锚点 (1,1)"));
    }

    // 3) 运行时强制 LOD0（--lod0）：全 tile 同级无级差边 → 12 块 LOD1 重建回无 skirt LOD0；
    //    4 块 LOD0 原本就无裙边（较细方），不重建。
    terrain.SetForceLod0(true);
    ET_CHECK(t, terrain.Config().forceLod0);
    terrain.Update(1.0f / 60.0f, cornerPos);
    ET_CHECK(t, terrain.Stats().submittedRebuilds == 28u); // (1,1) 已是 LOD0 无 skirt 不重建
    ET_CHECK(t, terrain.Stats().completedRebuilds == 16u && !terrain.IsSettled());
    ET_CHECK(t, SettleTerrain(terrain, cornerPos));
    {
        const TerrainSystem::TerrainStats& s = terrain.Stats();
        ET_CHECK(t, s.lodCounts[0] == 16 && s.lodCounts[1] == 0 && s.lodCounts[2] == 0);
        ET_CHECK(t, s.totalVertices == 4624u && s.totalIndices == 16u * 1536u);
        ET_CHECK(t, s.completedRebuilds == 28u);
    }

    // 4) 关闭强制 + 切回默认阈值：锚点 corner → 4 LOD0 + 12 LOD1；锚点原点 → 全 LOD0。
    terrain.SetForceLod0(false);
    terrain.Update(1.0f / 60.0f, cornerPos);
    ET_CHECK(t, SettleTerrain(terrain, cornerPos));
    ET_CHECK(t, terrain.Stats().lodCounts[0] == 4 && terrain.Stats().lodCounts[1] == 12);
    ET_CHECK(t, terrain.Stats().completedRebuilds == 40u);
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, terrain.Stats().lodCounts[0] == 16 && terrain.Stats().lodCounts[1] == 0 &&
                   terrain.Stats().lodCounts[2] == 0);
    ET_CHECK(t, terrain.Stats().totalVertices == 4624u);
    ET_CHECK(t, terrain.Stats().anchorCell == CellCoord{0, 0});
    ET_CHECK(t, terrain.Stats().completedRebuilds == 52u);

    // 5) 运行时阈值调整：lod0MaxRing=0 lod1MaxRing=0 → 仅锚点所在 chunk(0,0) LOD0，
    //    其余 3 chunk 共 12 tile 落 LOD2（覆盖 LOD2 等级与更大幅度顶点下降）。
    TerrainLodConfig narrow;
    narrow.lod0MaxRing = 0;
    narrow.lod1MaxRing = 0;
    narrow.maxUploadsPerFrame = 2;
    terrain.SetConfig(narrow);
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, terrain.Stats().submittedRebuilds == 64u);
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));
    {
        const TerrainSystem::TerrainStats& s = terrain.Stats();
        ET_CHECK(t, s.lodCounts[0] == 4 && s.lodCounts[1] == 0 && s.lodCounts[2] == 12);
        // 级差边只由较粗一方（LOD2）生成裙边：4 条 LOD2 级差边(×5)；LOD0 不生成。
        ET_CHECK(t, s.totalVertices == 4u * 289u + 12u * 25u + 4u * 5u);
        ET_CHECK(t, s.totalIndices == 4u * 1536u + 12u * 96u + 4u * 24u);
        ET_CHECK(t, s.totalVertices == 1476u && s.totalIndices == 7392u);
        ET_CHECK(t, s.completedRebuilds == 64u);
        ET_CHECK(t, s.totalVertices * 2u <= 4624u);
    }

    // 6) Invalidate(cell + 4 邻接)：5 个驻留 tile 失效重建；在途结果过期被丢弃。
    const std::size_t baseStale = terrain.Stats().staleDrops;
    const std::size_t baseCompleted = terrain.Stats().completedRebuilds;
    const std::size_t baseSubmitted = terrain.Stats().submittedRebuilds;
    terrain.Invalidate(CellCoord{0, 0});
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, terrain.Stats().submittedRebuilds == baseSubmitted + 5u);
    ET_CHECK(t, terrain.Stats().pendingRebuilds == 5);
    ET_CHECK(t, terrain.Stats().inFlightRebuilds == 5);
    // 结果尚未收割时再次失效：旧代次结果全部丢弃，再提交新代次 5 个。
    terrain.Invalidate(CellCoord{0, 0});
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));
    {
        const TerrainSystem::TerrainStats& s = terrain.Stats();
        ET_CHECK(t, s.staleDrops == baseStale + 5u);
        ET_CHECK(t, s.completedRebuilds == baseCompleted + 5u);
        ET_CHECK(t, s.submittedRebuilds == baseSubmitted + 10u);
        ET_CHECK(t, s.pendingRebuilds == 0 && s.totalVertices == 1476u);
    }

    // 7) 目标级在途变化：LOD2 结果尚未收割时切回（desired 变更）→ 结果按过期丢弃，不替换。
    const std::size_t staleBeforeLevel = terrain.Stats().staleDrops;
    const std::size_t completedBeforeLevel = terrain.Stats().completedRebuilds;
    const std::size_t submittedBeforeLevel = terrain.Stats().submittedRebuilds;
    terrain.SetConfig(cfg); // 锚点原点：全部 desired LOD0（12 块需重建：12 LOD2；4 LOD0 无裙边不重建）
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, terrain.Stats().submittedRebuilds == submittedBeforeLevel + 12u);
    terrain.SetConfig(narrow); // 立刻切回 desired LOD2（applied 已是 LOD2）
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));
    {
        const TerrainSystem::TerrainStats& s = terrain.Stats();
        ET_CHECK(t, s.staleDrops == staleBeforeLevel + 12u);
        ET_CHECK(t, s.completedRebuilds == completedBeforeLevel);
        ET_CHECK(t, s.submittedRebuilds == submittedBeforeLevel + 12u);
        ET_CHECK(t, s.lodCounts[2] == 12 && s.totalVertices == 1476u);
    }
    // 预算钳制：maxUploadsPerFrame=0 → 1。
    {
        TerrainLodConfig zeroBudget = narrow;
        zeroBudget.maxUploadsPerFrame = 0;
        terrain.SetConfig(zeroBudget);
        ET_CHECK(t, terrain.Config().maxUploadsPerFrame == 1);
    }

    // 8) OnSceneRebuilt（整场重载）：未保存脏 tile 与已建 LOD 网格保留，运行态不重建。
    terrain.SetConfig(cfg);
    terrain.SetForceLod0(true);
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));
    {
        const TerrainSystem::TerrainStats before = terrain.Stats();
        ET_CHECK(t, before.lodCounts[0] == 16 && before.totalVertices == 4624u);
        host.OnSceneRebuilt();
        ET_CHECK(t, host.TerrainCells().size() == 16u);
        ET_CHECK(t, !terrain.TerrainEntityOf(centerCell).IsNull());
        ET_CHECK(t, terrain.SampleHeight(CellOrigin(centerCell).x + 8.0f,
                                         CellOrigin(centerCell).z + 8.0f, outsideSentinel));
        terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
        const TerrainSystem::TerrainStats& after = terrain.Stats();
        ET_CHECK(t, terrain.IsSettled());
        ET_CHECK(t, after.lodCounts[0] == 16 && after.totalVertices == 4624u);
        ET_CHECK(t, after.submittedRebuilds == before.submittedRebuilds);
        ET_CHECK(t, after.completedRebuilds == before.completedRebuilds);
        ET_CHECK(t, after.pendingRebuilds == 0);
        ET_CHECK(t, host.TerrainDirtyCells().empty());
    }

    terrain.Unbind();
    ET_CHECK(t, !terrain.IsBound());
    ET_CHECK(t, terrain.TerrainEntityOf(centerCell).IsNull());
    ET_CHECK(t, terrain.IsSettled());
    host.Close();

    // 9) 卸载/重挂：loadRadius=0 单 cell，锚点移出后驻留列表清空、状态清理；移回重建。
    {
        StreamConfig streamCfg;
        streamCfg.loadRadius = 0;
        streamCfg.unloadRadius = 0;
        streamCfg.unloadDelaySec = 0.0f;
        Scene scene2("terrain_lod_stream");
        WorldHost host2(streamCfg);
        ET_CHECK(t, host2.Open(indexPath, scene2, nullptr));
        ET_CHECK(t, Settle(host2, glm::vec3{0.0f, 0.0f, 0.0f}));
        ET_CHECK(t, host2.TerrainCells().size() == 1u);
        TerrainSystem terrain2;
        terrain2.Bind(host2, scene2, nullptr);
        terrain2.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
        ET_CHECK(t, SettleTerrain(terrain2, glm::vec3{0.0f, 0.0f, 0.0f}));
        ET_CHECK(t, terrain2.Stats().residentTiles == 1);
        ET_CHECK(t, terrain2.Stats().totalVertices == 289u);
        const std::size_t completed2 = terrain2.Stats().completedRebuilds;
        ET_CHECK(t, completed2 == 1u);

        const glm::vec3 nonTerrainPos{40.0f, 0.0f, 0.0f}; // cell(2,0)：无 TERRAIN 段
        ET_CHECK(t, Settle(host2, nonTerrainPos));
        ET_CHECK(t, host2.TerrainCells().empty());
        terrain2.Update(1.0f / 60.0f, nonTerrainPos);
        ET_CHECK(t, terrain2.Stats().residentTiles == 0);
        ET_CHECK(t, terrain2.Stats().totalVertices == 0u);
        ET_CHECK(t, terrain2.Stats().lodCounts[0] == 0);
        ET_CHECK(t, terrain2.IsSettled());
        terrain2.Invalidate(CellCoord{0, 0}); // 非驻留失效为空操作
        ET_CHECK(t, terrain2.IsSettled());

        ET_CHECK(t, Settle(host2, glm::vec3{0.0f, 0.0f, 0.0f}));
        ET_CHECK(t, host2.TerrainCells().size() == 1u);
        terrain2.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
        ET_CHECK(t, SettleTerrain(terrain2, glm::vec3{0.0f, 0.0f, 0.0f}));
        ET_CHECK(t, terrain2.Stats().residentTiles == 1);
        ET_CHECK(t, terrain2.Stats().totalVertices == 289u);
        ET_CHECK(t, terrain2.Stats().completedRebuilds == 2u);
        terrain2.Unbind();
        host2.Close();
    }

    CleanTempDir();
}

// ---- M17.3 地形编辑：射线落点 / 跨 tile 边界 / 撤销重做 / 结构重建 / 往返一致 ----

void TestTerrainEditBrushUndo(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_lighting.scene", "terrain_edit", kTempDir,
                                     &packStats, &error, true));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, packStats.cells == 64);
    ET_CHECK(t, packStats.terrainCells == 16);
    const std::string indexPath = kTempDir + "/terrain_edit.world";

    Scene scene("terrain_edit");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, host.TerrainCells().size() == 16u);

    TerrainSystem terrain;
    terrain.Bind(host, scene, nullptr);
    terrain.SetForceLod0(true);
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));

    const CellCoord cell00{0, 0};
    const CellCoord cell10{1, 0};
    const TerrainTileData* initial00 = host.TerrainOf(cell00);
    const TerrainTileData* initial10 = host.TerrainOf(cell10);
    ET_CHECK(t, initial00 != nullptr && initial10 != nullptr);
    if (initial00 == nullptr || initial10 == nullptr) {
        terrain.Unbind();
        host.Close();
        CleanTempDir();
        return;
    }
    std::map<CellCoord, TerrainTileData> originals;
    for (const CellCoord& coord : host.TerrainCells()) {
        originals.emplace(coord, *host.TerrainOf(coord));
    }
    ET_CHECK(t, originals.size() == 16u);

    // 1) 指针射线落点：中心点命中 cell(0,0)，远处未命中，无效方向未命中。
    {
        TerrainRayHit hit;
        ET_CHECK(t, TerrainEdit::RaycastTerrain(host, glm::vec3{8.0f, 50.0f, 8.0f},
                                                glm::vec3{0.0f, -1.0f, 0.0f}, hit));
        ET_CHECK(t, hit.hit);
        ET_CHECK(t, hit.cell == cell00);
        float expectedH = 0.0f;
        ET_CHECK(t, initial00->SampleHeight(8.0f, 8.0f, expectedH));
        ET_CHECK(t, std::abs(hit.point.x - 8.0f) < 1.0e-4f);
        ET_CHECK(t, std::abs(hit.point.z - 8.0f) < 1.0e-4f);
        ET_CHECK(t, std::abs(hit.point.y - expectedH) < 1.0e-4f);
        ET_CHECK(t, SameFloatBits(hit.height, hit.point.y));

        TerrainRayHit miss;
        ET_CHECK(t, !TerrainEdit::RaycastTerrain(host, glm::vec3{1000.0f, 50.0f, 1000.0f},
                                                 glm::vec3{0.0f, -1.0f, 0.0f}, miss));
        ET_CHECK(t, !miss.hit);
        ET_CHECK(t, !TerrainEdit::RaycastTerrain(host, glm::vec3{8.0f, 50.0f, 8.0f},
                                                 glm::vec3{0.0f, 0.0f, 0.0f}, miss));
        ET_CHECK(t, !miss.hit);
    }

    // 2) 覆盖集合：跨边界/角落包含全部邻 tile；半径外只含单 tile；无效参数为空。
    {
        std::vector<CellCoord> cells;
        std::vector<CellCoord> missing;
        TerrainEdit::GatherBrushCells(host, 16.0f, 8.0f, 3.0f, cells, missing);
        ET_CHECK(t, missing.empty());
        ET_CHECK(t, cells == std::vector<CellCoord>({cell00, cell10}));
        TerrainEdit::GatherBrushCells(host, 16.0f, 16.0f, 0.5f, cells, missing);
        ET_CHECK(t, missing.empty());
        ET_CHECK(t, cells == std::vector<CellCoord>(
                                {CellCoord{0, 0}, CellCoord{1, 0}, CellCoord{0, 1}, CellCoord{1, 1}}));
        TerrainEdit::GatherBrushCells(host, 8.0f, 8.0f, 3.0f, cells, missing);
        ET_CHECK(t, missing.empty());
        ET_CHECK(t, cells == std::vector<CellCoord>({cell00}));
        TerrainEdit::GatherBrushCells(host, 8.0f, 8.0f, 0.0f, cells, missing);
        ET_CHECK(t, cells.empty() && missing.empty());
        TerrainEdit::GatherBrushCells(host, std::numeric_limits<float>::quiet_NaN(), 8.0f, 3.0f,
                                      cells, missing);
        ET_CHECK(t, cells.empty() && missing.empty());
    }

    // 2b) 角落四 cell 交界雕刻（环边缘）：四块全 pin，横纵边界副本逐位一致，取消全还原。
    {
        TerrainEditConfig cornerCfg;
        cornerCfg.brush = BrushType::Raise;
        cornerCfg.radius = 3.0f;
        cornerCfg.strength = 2.0f;
        TerrainEdit cornerEdit;
        cornerEdit.SetConfig(cornerCfg);
        const CellCoord cell01{0, 1};
        const CellCoord cell11{1, 1};
        TerrainRayHit cornerHit;
        cornerHit.hit = true;
        cornerHit.point = glm::vec3{16.0f, 0.0f, 16.0f};
        cornerHit.cell = cell00;
        cornerHit.height = 0.0f;
        ET_CHECK(t, cornerEdit.BeginStroke(host, &terrain, cornerHit));
        const std::vector<CellCoord> cornerCells{cell00, cell10, cell01, cell11};
        ET_CHECK(t, cornerEdit.StrokePins() == cornerCells);
        ET_CHECK(t, cornerEdit.CoverageCells() == cornerCells);
        for (const CellCoord& coord : cornerCells) {
            ET_CHECK(t, host.IsCellPinned(coord));
        }
        ET_CHECK(t, cornerEdit.ApplyStroke(host, &terrain, cornerHit, 0.5f));
        ET_CHECK(t, host.TerrainDirtyCells().empty());
        bool seamMatch = true;
        for (int row = 0; row < kTerrainTileGrid; ++row) {
            const std::size_t rIdx =
                static_cast<std::size_t>(row) * kTerrainTileGrid;
            const float r00 = host.TerrainOf(cell00)->heights[rIdx + 16u];
            const float l10 = host.TerrainOf(cell10)->heights[rIdx];
            const float r01 = host.TerrainOf(cell01)->heights[rIdx + 16u];
            const float l11 = host.TerrainOf(cell11)->heights[rIdx];
            if (!SameFloatBits(r00, l10) || !SameFloatBits(r01, l11)) {
                seamMatch = false;
            }
        }
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            const float t00 = host.TerrainOf(cell00)->heights[16u * kTerrainTileGrid +
                                                                 static_cast<std::size_t>(col)];
            const float b01 = host.TerrainOf(cell01)->heights[static_cast<std::size_t>(col)];
            const float t10 = host.TerrainOf(cell10)->heights[16u * kTerrainTileGrid +
                                                                 static_cast<std::size_t>(col)];
            const float b11 = host.TerrainOf(cell11)->heights[static_cast<std::size_t>(col)];
            if (!SameFloatBits(t00, b01) || !SameFloatBits(t10, b11)) {
                seamMatch = false;
            }
        }
        ET_CHECK(t, seamMatch);
        const float c00 = host.TerrainOf(cell00)->heights[16u * kTerrainTileGrid + 16u];
        const float c10 = host.TerrainOf(cell10)->heights[16u * kTerrainTileGrid];
        const float c01 = host.TerrainOf(cell01)->heights[16u];
        const float c11 = host.TerrainOf(cell11)->heights[0u];
        ET_CHECK(t, SameFloatBits(c00, c10) && SameFloatBits(c00, c01) &&
                       SameFloatBits(c00, c11));
        const float beforeCorner = originals[cell00].heights[16u * kTerrainTileGrid + 16u];
        ET_CHECK(t, std::abs((c00 - beforeCorner) - 1.0f) < 1.0e-4f);
        cornerEdit.CancelStroke(&host, &terrain);
        ET_CHECK(t, !cornerEdit.IsStroking());
        ET_CHECK(t, host.TerrainDirtyCells().empty());
        ET_CHECK(t, !host.IsCellPinned(cell00) && !host.IsCellPinned(cell10) &&
                       !host.IsCellPinned(cell01) && !host.IsCellPinned(cell11));
        bool cornerRestored = true;
        for (const CellCoord& coord : cornerCells) {
            if (!(*host.TerrainOf(coord) == originals[coord])) {
                cornerRestored = false;
            }
        }
        ET_CHECK(t, cornerRestored);
    }

    // 3) 取消 stroke：逐位还原、清 pin、不标脏、不入撤销栈。
    TerrainEditConfig cfg;
    cfg.brush = BrushType::Raise;
    cfg.radius = 3.0f;
    cfg.strength = 2.0f;
    {
        TerrainEdit edit;
        edit.SetConfig(cfg);
        TerrainRayHit hit;
        hit.hit = true;
        hit.point = glm::vec3{8.0f, 0.0f, 8.0f};
        hit.cell = cell00;
        hit.height = 0.0f;
        ET_CHECK(t, edit.BeginStroke(host, &terrain, hit));
        ET_CHECK(t, edit.IsStroking());
        ET_CHECK(t, edit.StrokePins() == std::vector<CellCoord>({cell00}));
        ET_CHECK(t, edit.CoverageCells() == std::vector<CellCoord>({cell00}));
        ET_CHECK(t, edit.IsAvailable());
        ET_CHECK(t, host.IsCellPinned(cell00));
        ET_CHECK(t, edit.ApplyStroke(host, &terrain, hit, 0.1f));
        ET_CHECK(t, !(*host.TerrainOf(cell00) == originals[cell00]));
        ET_CHECK(t, host.TerrainDirtyCells().empty());
        edit.CancelStroke(&host, &terrain);
        ET_CHECK(t, !edit.IsStroking());
        ET_CHECK(t, edit.StrokePins().empty());
        ET_CHECK(t, host.TerrainDirtyCells().empty());
        ET_CHECK(t, !host.IsCellPinned(cell00));
        bool restored = true;
        for (const CellCoord& coord : host.TerrainCells()) {
            if (!(*host.TerrainOf(coord) == originals[coord])) {
                restored = false;
            }
        }
        ET_CHECK(t, restored);
        terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
        ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));
    }

    // 4) 跨边界抬升：覆盖 {(0,0),(1,0)}、写前不脏、边界副本逐位一致、半径外逐位不变。
    const TerrainTileData before00 = originals[cell00];
    const TerrainTileData before10 = originals[cell10];
    bool originalBoundaryEqual = true;
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        const std::size_t idx00 =
            static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(16);
        const std::size_t idx10 = static_cast<std::size_t>(row) * kTerrainTileGrid;
        if (!SameFloatBits(before00.heights[idx00], before10.heights[idx10])) {
            originalBoundaryEqual = false;
        }
    }
    ET_CHECK(t, originalBoundaryEqual);

    TerrainEdit edit;
    edit.SetConfig(cfg);
    UndoStack undo;
    TerrainRayHit boundaryHit;
    boundaryHit.hit = true;
    boundaryHit.point = glm::vec3{16.0f, 0.0f, 8.0f};
    boundaryHit.cell = cell00;
    boundaryHit.height = 0.0f;
    ET_CHECK(t, edit.BeginStroke(host, &terrain, boundaryHit));
    ET_CHECK(t, edit.StrokePins() == std::vector<CellCoord>({cell00, cell10}));
    ET_CHECK(t, edit.CoverageCells() == std::vector<CellCoord>({cell00, cell10}));
    ET_CHECK(t, host.IsCellPinned(cell00) && host.IsCellPinned(cell10));
    ET_CHECK(t, edit.MissingCells().empty());
    ET_CHECK(t, edit.ApplyStroke(host, &terrain, boundaryHit, 0.5f));
    ET_CHECK(t, host.TerrainDirtyCells().empty());
    {
        const TerrainTileData& cur00 = *host.TerrainOf(cell00);
        const TerrainTileData& cur10 = *host.TerrainOf(cell10);
        bool allMatch = true;
        bool outsideUnchanged = true;
        for (const CellCoord& coord : {cell00, cell10}) {
            const TerrainTileData& src = originals[coord];
            const TerrainTileData& cur = *host.TerrainOf(coord);
            for (int row = 0; row < kTerrainTileGrid; ++row) {
                for (int col = 0; col < kTerrainTileGrid; ++col) {
                    const int gx = coord.x * kTerrainCellQuads + col;
                    const int gy = coord.y * kTerrainCellQuads + row;
                    const float dx = static_cast<float>(gx) - 16.0f;
                    const float dz = static_cast<float>(gy) - 8.0f;
                    const float distSq = dx * dx + dz * dz;
                    const std::size_t idx =
                        static_cast<std::size_t>(row) * kTerrainTileGrid +
                        static_cast<std::size_t>(col);
                    float expected = src.heights[idx];
                    if (distSq <= 3.0f * 3.0f) {
                        const float falloff =
                            TerrainBrushFalloff(std::sqrt(distSq), 3.0f);
                        expected = ApplyTerrainBrushToHeight(
                            BrushType::Raise, expected, 0.0f, falloff, 2.0f, 0.5f, 0.0f);
                    } else if (!SameFloatBits(cur.heights[idx], src.heights[idx])) {
                        outsideUnchanged = false;
                    }
                    if (!SameFloatBits(cur.heights[idx], expected)) {
                        allMatch = false;
                    }
                }
            }
            ET_CHECK(t, cur.weights == src.weights && cur.layers == src.layers &&
                           cur.layerCount == src.layerCount && cur.tint == src.tint &&
                           cur.receiveLight == src.receiveLight);
        }
        ET_CHECK(t, allMatch);
        ET_CHECK(t, outsideUnchanged);
        // 半径边界（距离恰为 radius，falloff=0）逐位不变。
        ET_CHECK(t, SameFloatBits(cur00.heights[8u * kTerrainTileGrid + 13u],
                                  before00.heights[8u * kTerrainTileGrid + 13u]));
        // 边界重复顶点每行逐位相等，中心顶点 +1。
        for (int row = 0; row < kTerrainTileGrid; ++row) {
            const std::size_t idx00 =
                static_cast<std::size_t>(row) * kTerrainTileGrid + 16u;
            const std::size_t idx10 = static_cast<std::size_t>(row) * kTerrainTileGrid;
            ET_CHECK(t, SameFloatBits(cur00.heights[idx00], cur10.heights[idx10]));
        }
        const float h0 = before00.heights[8u * kTerrainTileGrid + 16u];
        const float h1 = cur00.heights[8u * kTerrainTileGrid + 16u];
        ET_CHECK(t, std::abs((h1 - h0) - 1.0f) < 1.0e-4f);
        ET_CHECK(t, SameFloatBits(h1, cur10.heights[8u * kTerrainTileGrid]));
        bool othersUnchanged = true;
        for (const CellCoord& coord : host.TerrainCells()) {
            if (coord == cell00 || coord == cell10) {
                continue;
            }
            if (!(*host.TerrainOf(coord) == originals[coord])) {
                othersUnchanged = false;
            }
        }
        ET_CHECK(t, othersUnchanged);
    }

    // 5) 提交：自定义命令入栈 + 标记地形脏 + pin 保留，其余 cell 不脏。
    ET_CHECK(t, edit.EndStroke(host, &terrain, &undo));
    ET_CHECK(t, !edit.IsStroking());
    ET_CHECK(t, edit.StrokePins().empty());
    ET_CHECK(t, undo.UndoDepth() == 1u);
    ET_CHECK(t, undo.IsDirty());
    ET_CHECK(t, undo.UndoName() != nullptr && std::string(undo.UndoName()) == "地形抬升");
    ET_CHECK(t, host.TerrainDirtyCells() ==
                   std::vector<CellCoord>({cell00, cell10}));
    ET_CHECK(t, host.DirtyCells().empty());
    ET_CHECK(t, host.IsCellPinned(cell00) && host.IsCellPinned(cell10));
    ET_CHECK(t, !host.IsCellPinned(CellCoord{0, 1}));
    const TerrainTileData after00 = *host.TerrainOf(cell00);
    const TerrainTileData after10 = *host.TerrainOf(cell10);
    ET_CHECK(t, !(after00 == before00));
    ET_CHECK(t, !(after10 == before10));
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));

    // 6) 撤销/重做：逐 tile 全量还原一致（含边界副本）。
    ET_CHECK(t, undo.Undo());
    ET_CHECK(t, undo.RedoDepth() == 1u);
    ET_CHECK(t, undo.RedoName() != nullptr && std::string(undo.RedoName()) == "地形抬升");
    ET_CHECK(t, *host.TerrainOf(cell00) == before00);
    ET_CHECK(t, *host.TerrainOf(cell10) == before10);
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        const std::size_t idx00 = static_cast<std::size_t>(row) * kTerrainTileGrid + 16u;
        const std::size_t idx10 = static_cast<std::size_t>(row) * kTerrainTileGrid;
        ET_CHECK(t, SameFloatBits(host.TerrainOf(cell00)->heights[idx00],
                                  host.TerrainOf(cell10)->heights[idx10]));
    }
    ET_CHECK(t, host.TerrainDirtyCells() ==
                   std::vector<CellCoord>({cell00, cell10}));
    ET_CHECK(t, undo.Redo());
    ET_CHECK(t, *host.TerrainOf(cell00) == after00);
    ET_CHECK(t, *host.TerrainOf(cell10) == after10);
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        const std::size_t idx00 = static_cast<std::size_t>(row) * kTerrainTileGrid + 16u;
        const std::size_t idx10 = static_cast<std::size_t>(row) * kTerrainTileGrid;
        ET_CHECK(t, SameFloatBits(host.TerrainOf(cell00)->heights[idx00],
                                  host.TerrainOf(cell10)->heights[idx10]));
    }
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));

    // 7) 结构重建（整场快照重载 → OnSceneRebuilt 钩子）：未保存脏 tile/脏 pin 与
    //    TerrainSystem 运行态保留；结构撤销后地形撤销/重做仍逐位正确。
    {
        const TerrainSystem::TerrainStats beforeStats = terrain.Stats();
        ET_CHECK(t, beforeStats.residentTiles == 16);
        const std::string snapshot = SceneSerializer::SaveToString(scene, true);
        ET_CHECK(t, !snapshot.empty());
        ET_CHECK(t, SceneSerializer::LoadFromString(scene, snapshot, &error));
        ET_CHECK(t, error.empty());
        scene.RefreshTransforms();
        host.OnSceneRebuilt();
        ET_CHECK(t, host.TerrainCells().size() == 16u);
        ET_CHECK(t, *host.TerrainOf(cell00) == after00);
        ET_CHECK(t, *host.TerrainOf(cell10) == after10);
        ET_CHECK(t, host.IsTerrainDirty(cell00) && host.IsTerrainDirty(cell10));
        ET_CHECK(t, host.IsCellPinned(cell00) && host.IsCellPinned(cell10));
        ET_CHECK(t, !terrain.TerrainEntityOf(cell00).IsNull());
        float sampled = 0.0f;
        float expected = 0.0f;
        ET_CHECK(t, host.TerrainOf(cell00)->SampleHeight(15.5f, 8.0f, expected));
        ET_CHECK(t, terrain.SampleHeight(15.5f, 8.0f, sampled));
        ET_CHECK(t, SameFloatBits(sampled, expected));
        const TerrainSystem::TerrainStats afterReload = terrain.Stats();
        ET_CHECK(t, afterReload.residentTiles == 16);
        terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
        ET_CHECK(t, terrain.IsSettled());
        ET_CHECK(t, terrain.Stats().submittedRebuilds == beforeStats.submittedRebuilds);
        ET_CHECK(t, terrain.Stats().residentTiles == 16);
    }
    ET_CHECK(t, undo.Undo());
    ET_CHECK(t, *host.TerrainOf(cell00) == before00);
    ET_CHECK(t, *host.TerrainOf(cell10) == before10);
    ET_CHECK(t, host.IsTerrainDirty(cell00) && host.IsTerrainDirty(cell10));
    {
        float sampled = 0.0f;
        float expected = 0.0f;
        ET_CHECK(t, host.TerrainOf(cell10)->SampleHeight(16.5f, 8.0f, expected));
        ET_CHECK(t, terrain.SampleHeight(16.5f, 8.0f, sampled));
        ET_CHECK(t, SameFloatBits(sampled, expected));
    }
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, undo.Redo());
    ET_CHECK(t, *host.TerrainOf(cell00) == after00);
    ET_CHECK(t, *host.TerrainOf(cell10) == after10);
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));

    // 8) 保存后清脏/解 pin，重开逐位一致且 tile mesh 数据一致（rendercheck 往返基础）。
    ET_CHECK(t, host.Save(&error));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, host.TerrainDirtyCells().empty());
    ET_CHECK(t, host.DirtyCells().empty());
    ET_CHECK(t, !host.IsCellPinned(cell00) && !host.IsCellPinned(cell10));
    ET_CHECK(t, *host.TerrainOf(cell00) == after00);
    {
        Scene scene2("terrain_edit_reopen");
        WorldHost host2;
        ET_CHECK(t, host2.Open(indexPath, scene2, nullptr));
        ET_CHECK(t, Settle(host2, glm::vec3{0.0f, 0.0f, 0.0f}));
        ET_CHECK(t, host2.TerrainCells().size() == 16u);
        ET_CHECK(t, host2.TerrainDirtyCells().empty());
        const TerrainTileData* r00 = host2.TerrainOf(cell00);
        const TerrainTileData* r10 = host2.TerrainOf(cell10);
        ET_CHECK(t, r00 != nullptr && *r00 == after00);
        ET_CHECK(t, r10 != nullptr && *r10 == after10);
        if (r00 != nullptr && r10 != nullptr) {
            for (int row = 0; row < kTerrainTileGrid; ++row) {
                const std::size_t idx00 =
                    static_cast<std::size_t>(row) * kTerrainTileGrid + 16u;
                const std::size_t idx10 = static_cast<std::size_t>(row) * kTerrainTileGrid;
                ET_CHECK(t, SameFloatBits(r00->heights[idx00], r10->heights[idx10]));
            }
            bool allReloadMatch = true;
            for (const CellCoord& coord : host2.TerrainCells()) {
                if (coord == cell00 || coord == cell10) {
                    continue;
                }
                if (!(*host2.TerrainOf(coord) == originals[coord])) {
                    allReloadMatch = false;
                }
            }
            ET_CHECK(t, allReloadMatch);
            for (const CellCoord& coord : {cell00, cell10}) {
                const MeshData meshA = MakeTerrainTileMeshData(*host.TerrainOf(coord));
                const MeshData meshB = MakeTerrainTileMeshData(*host2.TerrainOf(coord));
                ET_CHECK(t, meshA.vertices.size() == meshB.vertices.size());
                ET_CHECK(t, meshA.indices.size() == meshB.indices.size());
                ET_CHECK(t, meshA.vertices.size() == kTerrainTileVertices);
                ET_CHECK(t, std::memcmp(meshA.vertices.data(), meshB.vertices.data(),
                                        meshA.vertices.size() * sizeof(MeshVertex)) == 0);
                ET_CHECK(t, std::memcmp(meshA.indices.data(), meshB.indices.data(),
                                        meshA.indices.size() * sizeof(u32)) == 0);
            }
        }
        ET_CHECK(t, RendererMatchesTile(FindByName(scene2, "terrain_0_0"), after00));
        ET_CHECK(t, RendererMatchesTile(FindByName(scene2, "terrain_1_0"), after10));
        host2.Close();
    }
    undo.Clear();
    terrain.Unbind();
    host.Close();
    CleanTempDir();
}

// ---- M17.3 未驻留覆盖不足（浅驻留）：笔刷变灰/原因/拒绝起始 + Update 状态机 ----

void TestTerrainEditStreamingCoverage(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_lighting.scene", "terrain_edit_stream", kTempDir,
                                     &packStats, &error, true));
    ET_CHECK(t, error.empty());
    const std::string indexPath = kTempDir + "/terrain_edit_stream.world";

    StreamConfig streamCfg;
    streamCfg.loadRadius = 0;
    streamCfg.unloadRadius = 0;
    streamCfg.unloadDelaySec = 0.0f;
    Scene scene("terrain_edit_stream");
    WorldHost host(streamCfg);
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, host.TerrainCells().size() == 1u);
    const CellCoord cell00{0, 0};
    const CellCoord cell10{1, 0};
    const TerrainTileData* initialTile = host.TerrainOf(cell00);
    ET_CHECK(t, initialTile != nullptr);
    if (initialTile == nullptr) {
        host.Close();
        CleanTempDir();
        return;
    }
    const TerrainTileData original = *initialTile;

    TerrainSystem terrain;
    terrain.Bind(host, scene, nullptr);
    terrain.SetForceLod0(true);
    terrain.Update(1.0f / 60.0f, glm::vec3{0.0f, 0.0f, 0.0f});
    ET_CHECK(t, SettleTerrain(terrain, glm::vec3{0.0f, 0.0f, 0.0f}));

    TerrainEdit edit;
    TerrainEditConfig cfg;
    cfg.brush = BrushType::Raise;
    cfg.radius = 3.0f;
    cfg.strength = 2.0f;
    edit.SetConfig(cfg);
    edit.SetEnabled(true);
    UndoStack undo;

    auto makeDownRay = [](float x, float z) {
        TerrainEditInput in;
        in.dt = 1.0f / 60.0f;
        in.worldMode = true;
        in.editable = true;
        in.view3D = true;
        in.pointerInView = true;
        in.hasRay = true;
        in.rayOrigin = glm::vec3{x, 50.0f, z};
        in.rayDir = glm::vec3{0.0f, -1.0f, 0.0f};
        return in;
    };

    // 1) 半径覆盖到未驻留邻 cell(1,0)：悬停可用=false，原因含缺失 cell；按下不启动。
    {
        TerrainEditInput in = makeDownRay(15.5f, 8.0f);
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, edit.HoverHit().hit);
        ET_CHECK(t, edit.HoverHit().cell == cell00);
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason().find("(1, 0)") != std::string::npos);
        ET_CHECK(t, edit.UnavailableReason().find("未驻留") != std::string::npos);
        ET_CHECK(t, edit.CoverageCells() == std::vector<CellCoord>({cell00}));
        ET_CHECK(t, edit.MissingCells() == std::vector<CellCoord>({cell10}));
        in.primaryPressed = true;
        in.primaryDown = true;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsStroking());
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, *host.TerrainOf(cell00) == original);
        ET_CHECK(t, host.TerrainDirtyCells().empty());
        ET_CHECK(t, undo.UndoDepth() == 0u);
        TerrainRayHit direct;
        direct.hit = true;
        direct.point = glm::vec3{15.5f, 0.0f, 8.0f};
        direct.cell = cell00;
        direct.height = 0.0f;
        ET_CHECK(t, !edit.BeginStroke(host, &terrain, direct));
        ET_CHECK(t, !edit.IsStroking());
    }

    // 2) 中心可用：按下开始 → Alt 取消逐位还原/清 pin；按下松开立即提交入撤销栈。
    {
        TerrainEditInput in = makeDownRay(8.0f, 8.0f);
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason().empty());
        ET_CHECK(t, edit.HoverHit().cell == cell00);
        ET_CHECK(t, edit.CoverageCells() == std::vector<CellCoord>({cell00}));
        ET_CHECK(t, edit.MissingCells().empty());

        const TerrainTileData beforeCenter = *host.TerrainOf(cell00);
        in.primaryPressed = true;
        in.primaryDown = true;
        in.dt = 0.016f;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, edit.IsStroking());
        ET_CHECK(t, edit.StrokePins() == std::vector<CellCoord>({cell00}));
        ET_CHECK(t, host.IsCellPinned(cell00));
        ET_CHECK(t, !(*host.TerrainOf(cell00) == beforeCenter));
        ET_CHECK(t, host.TerrainDirtyCells().empty());
        ET_CHECK(t, undo.UndoDepth() == 0u);

        in.primaryPressed = false;
        in.altHeld = true;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsStroking());
        ET_CHECK(t, edit.StrokePins().empty());
        ET_CHECK(t, *host.TerrainOf(cell00) == beforeCenter);
        ET_CHECK(t, host.TerrainDirtyCells().empty());
        ET_CHECK(t, !host.IsCellPinned(cell00));
        ET_CHECK(t, undo.UndoDepth() == 0u);

        in.altHeld = false;
        in.primaryPressed = true;
        in.primaryDown = false;
        in.dt = 1.0f / 60.0f;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsStroking());
        ET_CHECK(t, host.TerrainDirtyCells() == std::vector<CellCoord>({cell00}));
        ET_CHECK(t, host.IsCellPinned(cell00));
        ET_CHECK(t, undo.UndoDepth() == 1u);
        ET_CHECK(t, undo.UndoName() != nullptr && std::string(undo.UndoName()) == "地形抬升");
        const TerrainTileData committed = *host.TerrainOf(cell00);
        ET_CHECK(t, !(committed == beforeCenter));
        ET_CHECK(t, undo.Undo());
        ET_CHECK(t, *host.TerrainOf(cell00) == beforeCenter);
        ET_CHECK(t, host.TerrainDirtyCells() == std::vector<CellCoord>({cell00}));
        ET_CHECK(t, undo.Redo());
        ET_CHECK(t, *host.TerrainOf(cell00) == committed);
    }

    // 3) Update 状态机原因：未启用/非世界/播放/2D/不在视图/无射线/未命中。
    {
        TerrainEditInput base = makeDownRay(8.0f, 8.0f);
        edit.SetEnabled(false);
        edit.Update(&host, &terrain, &undo, base);
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason().empty());
        edit.SetEnabled(true);

        TerrainEditInput in = base;
        in.worldMode = false;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason() == "请选中带 Terrain 组件的实体");
        in = base;
        in.editable = false;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason() == "播放中不可雕刻");
        in = base;
        in.view3D = false;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason() == "地形雕刻需切换到 3D 视图");
        in = base;
        in.pointerInView = false;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason() == "指针不在场景视图内");
        in = base;
        in.hasRay = false;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason() == "无法生成相机射线");
        in = base;
        in.rayOrigin = glm::vec3{1000.0f, 50.0f, 1000.0f};
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, !edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason() == "指针未命中已驻留地形");
        in = base;
        edit.Update(&host, &terrain, &undo, in);
        ET_CHECK(t, edit.IsAvailable());
        ET_CHECK(t, edit.UnavailableReason().empty());
    }

    edit.ResetRuntime();
    edit.SetEnabled(false);
    undo.Clear();
    terrain.Unbind();
    host.Close();
    CleanTempDir();
}


// ---- M17.4 绘制层笔刷：权重软边归一化 / 跨 tile 一致 / 撤销重做取消 / 4 层上限 ----

void TestTerrainPaintLayerWeights(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_lighting.scene", "terrain_paint", kTempDir,
                                     &packStats, &error, true));
    ET_CHECK(t, error.empty());
    const std::string indexPath = kTempDir + "/terrain_paint.world";

    Scene scene("terrain_paint");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, host.TerrainCells().size() == 16u);
    const CellCoord cell00{0, 0};
    const CellCoord cell10{1, 0};
    const TerrainTileData* initial00 = host.TerrainOf(cell00);
    const TerrainTileData* initial10 = host.TerrainOf(cell10);
    ET_CHECK(t, initial00 != nullptr && initial10 != nullptr);
    if (initial00 == nullptr || initial10 == nullptr) {
        host.Close();
        CleanTempDir();
        return;
    }
    const TerrainTileData before00 = *initial00;
    const TerrainTileData before10 = *initial10;
    std::map<CellCoord, TerrainTileData> originals;
    for (const CellCoord& coord : host.TerrainCells()) {
        originals.emplace(coord, *host.TerrainOf(coord));
    }
    ET_CHECK(t, before00.layerCount == 1u && before10.layerCount == 1u);
    ET_CHECK(t, std::string(TerrainBrushTypeName(BrushType::PaintLayer)) == "绘制层");

    TerrainEdit edit;
    TerrainEditConfig cfg;
    cfg.brush = BrushType::PaintLayer;
    cfg.radius = 3.0f;
    cfg.strength = 2.0f;
    cfg.layerIndex = 1;
    edit.SetConfig(cfg);
    ET_CHECK(t, edit.Config().brush == BrushType::PaintLayer);
    ET_CHECK(t, edit.Config().layerIndex == 1);
    cfg.layerIndex = 99;
    edit.SetConfig(cfg);
    ET_CHECK(t, edit.Config().layerIndex == 3);
    cfg.layerIndex = -4;
    edit.SetConfig(cfg);
    ET_CHECK(t, edit.Config().layerIndex == 0);
    edit.SetConfig(cfg = [] {
        TerrainEditConfig c;
        c.brush = BrushType::PaintLayer;
        c.radius = 3.0f;
        c.strength = 2.0f;
        c.layerIndex = 1;
        return c;
    }());

    TerrainRayHit hit;
    hit.hit = true;
    hit.point = glm::vec3{16.0f, 0.0f, 8.0f};
    hit.cell = cell00;
    hit.height = 0.0f;
    UndoStack undo;

    // 1) 跨边界绘制第 2 层（预览态）：软边权重、和恒 255、未用层 0、边界副本逐字节一致；取消还原。
    ET_CHECK(t, edit.BeginStroke(host, nullptr, hit));
    ET_CHECK(t, edit.StrokePins() == std::vector<CellCoord>({cell00, cell10}));
    ET_CHECK(t, edit.ApplyStroke(host, nullptr, hit, 0.5f));
    ET_CHECK(t, host.TerrainDirtyCells().empty());
    {
        const TerrainTileData& cur00 = *host.TerrainOf(cell00);
        const TerrainTileData& cur10 = *host.TerrainOf(cell10);
        ET_CHECK(t, cur00.layerCount == 2u && cur10.layerCount == 2u);
        ET_CHECK(t, cur00.layers[1].uvScale > 0.0f && cur10.layers[1].uvScale > 0.0f);
        ET_CHECK(t, std::memcmp(cur00.heights.data(), before00.heights.data(),
                                sizeof(before00.heights)) == 0);
        ET_CHECK(t, std::memcmp(cur10.heights.data(), before10.heights.data(),
                                sizeof(before10.heights)) == 0);
        bool sumsOk = true;
        bool unusedOk = true;
        bool outsideOk = true;
        bool hasSoft = false;
        for (const CellCoord& coord : {cell00, cell10}) {
            const TerrainTileData& cur = *host.TerrainOf(coord);
            const TerrainTileData& old = coord == cell00 ? before00 : before10;
            for (int row = 0; row < kTerrainTileGrid; ++row) {
                for (int col = 0; col < kTerrainTileGrid; ++col) {
                    const int gx = coord.x * kTerrainCellQuads + col;
                    const int gy = coord.y * kTerrainCellQuads + row;
                    const float dx = static_cast<float>(gx) - 16.0f;
                    const float dz = static_cast<float>(gy) - 8.0f;
                    const std::size_t index =
                        static_cast<std::size_t>(row) * kTerrainTileGrid +
                        static_cast<std::size_t>(col);
                    const u8 w0 = cur.weights[index * 4u + 0u];
                    const u8 w1 = cur.weights[index * 4u + 1u];
                    const u8 w2 = cur.weights[index * 4u + 2u];
                    const u8 w3 = cur.weights[index * 4u + 3u];
                    if (static_cast<int>(w0) + static_cast<int>(w1) + static_cast<int>(w2) +
                            static_cast<int>(w3) != 255) {
                        sumsOk = false;
                    }
                    if (w2 != 0u || w3 != 0u) {
                        unusedOk = false;
                    }
                    if (dx * dx + dz * dz > 3.0f * 3.0f &&
                        std::memcmp(&cur.weights[index * 4u], &old.weights[index * 4u], 4u) != 0) {
                        outsideOk = false;
                    }
                    if (w1 > 0u && w1 < 255u) {
                        hasSoft = true;
                    }
                }
            }
        }
        ET_CHECK(t, sumsOk);
        ET_CHECK(t, unusedOk);
        ET_CHECK(t, outsideOk);
        ET_CHECK(t, hasSoft);
        // 边界 (16,8) 中心：alpha = 2*0.5 = 1 → 第 2 层满权重。
        const std::size_t r00 = 8u * kTerrainTileGrid + 16u;
        const std::size_t r10 = 8u * kTerrainTileGrid;
        ET_CHECK(t, cur00.weights[r00 * 4u + 1u] == 255u && cur00.weights[r00 * 4u + 0u] == 0u);
        ET_CHECK(t, cur10.weights[r10 * 4u + 1u] == 255u && cur10.weights[r10 * 4u + 0u] == 0u);
        bool boundaryWeightsEqual = true;
        for (int row = 0; row < kTerrainTileGrid; ++row) {
            const std::size_t idx00 = static_cast<std::size_t>(row) * kTerrainTileGrid + 16u;
            const std::size_t idx10 = static_cast<std::size_t>(row) * kTerrainTileGrid;
            if (std::memcmp(&cur00.weights[idx00 * 4u], &cur10.weights[idx10 * 4u], 4u) != 0) {
                boundaryWeightsEqual = false;
            }
        }
        ET_CHECK(t, boundaryWeightsEqual);
        bool othersUnchanged = true;
        for (const auto& [coord, tile] : originals) {
            if (coord == cell00 || coord == cell10) {
                continue;
            }
            if (!(*host.TerrainOf(coord) == tile)) {
                othersUnchanged = false;
            }
        }
        ET_CHECK(t, othersUnchanged);
        ET_CHECK(t, RendererMatchesTile(FindByName(scene, "terrain_0_0"), cur00));
        ET_CHECK(t, RendererMatchesTile(FindByName(scene, "terrain_1_0"), cur10));
    }
    edit.CancelStroke(&host, nullptr);
    ET_CHECK(t, !edit.IsStroking());
    ET_CHECK(t, edit.StrokePins().empty());
    ET_CHECK(t, *host.TerrainOf(cell00) == before00);
    ET_CHECK(t, *host.TerrainOf(cell10) == before10);
    ET_CHECK(t, host.TerrainOf(cell00)->layerCount == 1u);
    ET_CHECK(t, host.TerrainDirtyCells().empty());
    ET_CHECK(t, undo.UndoDepth() == 0u);

    // 2) 正式提交 + 撤销/重做：TileChange 同时携带 heights/weights/layerCount。
    ET_CHECK(t, edit.BeginStroke(host, nullptr, hit));
    ET_CHECK(t, edit.ApplyStroke(host, nullptr, hit, 0.5f));
    const TerrainTileData painted00 = *host.TerrainOf(cell00);
    const TerrainTileData painted10 = *host.TerrainOf(cell10);
    ET_CHECK(t, edit.EndStroke(host, nullptr, &undo));
    ET_CHECK(t, undo.UndoDepth() == 1u);
    ET_CHECK(t, undo.UndoName() != nullptr && std::string(undo.UndoName()) == "地形绘制层");
    ET_CHECK(t, host.TerrainDirtyCells() == std::vector<CellCoord>({cell00, cell10}));
    ET_CHECK(t, *host.TerrainOf(cell00) == painted00);
    ET_CHECK(t, *host.TerrainOf(cell10) == painted10);

    ET_CHECK(t, undo.Undo());
    ET_CHECK(t, *host.TerrainOf(cell00) == before00);
    ET_CHECK(t, *host.TerrainOf(cell10) == before10);
    ET_CHECK(t, host.TerrainOf(cell00)->layerCount == 1u);
    ET_CHECK(t, host.TerrainOf(cell00)->weights == before00.weights);
    ET_CHECK(t, undo.Redo());
    ET_CHECK(t, *host.TerrainOf(cell00) == painted00);
    ET_CHECK(t, *host.TerrainOf(cell10) == painted10);
    ET_CHECK(t, std::memcmp(host.TerrainOf(cell00)->weights.data(), painted00.weights.data(),
                            kTerrainTileWeightBytes) == 0);

    // 3) 4 层上限：绘制第 4 层自动扩到 layerCount=4，新层 uvScale 合法，权重和仍 255。
    {
        TerrainEdit layer4;
        TerrainEditConfig cfg4 = cfg;
        cfg4.layerIndex = 3;
        cfg4.radius = 2.0f;
        cfg4.strength = 4.0f;
        layer4.SetConfig(cfg4);
        TerrainRayHit hitCenter;
        hitCenter.hit = true;
        hitCenter.point = glm::vec3{8.0f, 0.0f, 8.0f};
        hitCenter.cell = cell00;
        hitCenter.height = 0.0f;
        UndoStack undo4;
        ET_CHECK(t, layer4.BeginStroke(host, nullptr, hitCenter));
        ET_CHECK(t, layer4.ApplyStroke(host, nullptr, hitCenter, 0.5f));
        ET_CHECK(t, layer4.EndStroke(host, nullptr, &undo4));
        ET_CHECK(t, undo4.UndoDepth() == 1u);
        const TerrainTileData tile4 = *host.TerrainOf(cell00);
        ET_CHECK(t, tile4.layerCount == 4u);
        bool layersValid = true;
        for (int i = 0; i < 4; ++i) {
            if (!(tile4.layers[static_cast<std::size_t>(i)].uvScale > 0.0f)) {
                layersValid = false;
            }
        }
        ET_CHECK(t, layersValid);
        bool sumsOk = true;
        bool fourthUsed = false;
        for (std::size_t v = 0; v < kTerrainTileVertices; ++v) {
            const int sum = static_cast<int>(tile4.weights[v * 4u + 0u]) +
                            static_cast<int>(tile4.weights[v * 4u + 1u]) +
                            static_cast<int>(tile4.weights[v * 4u + 2u]) +
                            static_cast<int>(tile4.weights[v * 4u + 3u]);
            if (sum != 255) {
                sumsOk = false;
            }
            if (tile4.weights[v * 4u + 3u] > 0u) {
                fourthUsed = true;
            }
        }
        ET_CHECK(t, sumsOk);
        ET_CHECK(t, fourthUsed);
        ET_CHECK(t, undo4.Undo());
        ET_CHECK(t, *host.TerrainOf(cell00) == painted00);
        ET_CHECK(t, undo4.Redo());
        ET_CHECK(t, *host.TerrainOf(cell00) == tile4);
        ET_CHECK(t, undo4.Undo());
    }

    // 4) 保存后重开：权重逐字节往返 + tile mesh 顶点权重一致。
    ET_CHECK(t, host.Save(&error));
    ET_CHECK(t, error.empty());
    {
        Scene scene2("terrain_paint_reopen");
        WorldHost host2;
        ET_CHECK(t, host2.Open(indexPath, scene2, nullptr));
        ET_CHECK(t, Settle(host2, glm::vec3{0.0f, 0.0f, 0.0f}));
        ET_CHECK(t, host2.TerrainOf(cell00) != nullptr && *host2.TerrainOf(cell00) == painted00);
        ET_CHECK(t, host2.TerrainOf(cell10) != nullptr && *host2.TerrainOf(cell10) == painted10);
        if (host2.TerrainOf(cell00) != nullptr) {
            ET_CHECK(t, std::memcmp(host2.TerrainOf(cell00)->weights.data(),
                                    painted00.weights.data(), kTerrainTileWeightBytes) == 0);
            const MeshData mesh = MakeTerrainTileMeshData(*host2.TerrainOf(cell00));
            bool meshWeightsOk = mesh.vertices.size() == kTerrainTileVertices;
            for (std::size_t v = 0; v < mesh.vertices.size() && meshWeightsOk; ++v) {
                const glm::u8vec4 expected{painted00.weights[v * 4u + 0u],
                                           painted00.weights[v * 4u + 1u],
                                           painted00.weights[v * 4u + 2u],
                                           painted00.weights[v * 4u + 3u]};
                if (mesh.vertices[v].weights != expected) {
                    meshWeightsOk = false;
                }
            }
            ET_CHECK(t, meshWeightsOk);
        }
        host2.Close();
    }

    undo.Clear();
    host.Close();
    CleanTempDir();
}

void TestHeightmapImportWorld(TestContext& t) {
    CleanTempDir();
    HeightmapImportOptions options;
    options.heightScale = 12.0f;
    options.layerTexturePaths[0] = "textures/terrain/checker_a.png";
    options.layerTexturePaths[1] = "textures/terrain/checker_b.png";
    options.layerUvScales = {8.0f, 4.0f, 8.0f, 8.0f};
    options.centerOrigin = true;

    HeightmapImportStats stats;
    std::string error;
    ET_CHECK(t, GenerateWorldFromHeightmap("textures/terrain/heightmap_256.png", "heightmap_test",
                                           kTempDir, options, &stats, &error));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, stats.sourceWidth == 256 && stats.sourceHeight == 256);
    ET_CHECK(t, stats.sampleGridX == 257 && stats.sampleGridY == 257);
    ET_CHECK(t, stats.tilesX == 16 && stats.tilesY == 16 && stats.cells == 256);
    ET_CHECK(t, std::isfinite(stats.minHeight) && std::isfinite(stats.maxHeight) &&
                   stats.maxHeight > stats.minHeight);
    ET_CHECK(t, stats.packageBytes > 0u);

    WorldIndex index;
    ET_CHECK(t, WorldIndex::Load(kTempDir + "/heightmap_test.world", index, &error));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, index.cells.size() == 256u);
    ET_CHECK(t, index.name == "heightmap_test");

    std::map<CellCoord, TerrainTileData> decodedTiles;
    bool decodeOk = true;
    bool materialOk = true;
    bool weightsOk = true;
    for (const WorldCellEntry& entry : index.cells) {
        const auto bytes = FileSystem::ReadBinary(kTempDir + "/" + entry.package);
        if (!bytes) {
            decodeOk = false;
            continue;
        }
        CellPackage package;
        if (!CellPackage::Decode(*bytes, package)) {
            decodeOk = false;
            continue;
        }
        const CellSegment* segment = package.Find(CellSegmentType::Terrain);
        TerrainTileData tile;
        if (segment == nullptr || !DecodeTerrainTile(segment->payload, tile) ||
            tile.cell != entry.coord) {
            decodeOk = false;
            continue;
        }
        if (tile.layerCount != 2u ||
            tile.layers[0].texturePath != "textures/terrain/checker_a.png" ||
            !SameFloatBits(tile.layers[0].uvScale, 8.0f) ||
            tile.layers[1].texturePath != "textures/terrain/checker_b.png" ||
            !SameFloatBits(tile.layers[1].uvScale, 4.0f)) {
            materialOk = false;
        }
        for (std::size_t v = 0; v < kTerrainTileVertices; ++v) {
            if (tile.weights[v * 4u + 0u] != 255u || tile.weights[v * 4u + 1u] != 0u ||
                tile.weights[v * 4u + 2u] != 0u || tile.weights[v * 4u + 3u] != 0u) {
                weightsOk = false;
            }
        }
        decodedTiles.emplace(entry.coord, tile);
    }
    ET_CHECK(t, decodeOk);
    ET_CHECK(t, decodedTiles.size() == 256u);
    ET_CHECK(t, materialOk);
    ET_CHECK(t, weightsOk);
    ET_CHECK(t, decodedTiles.contains(CellCoord{-8, -8}) &&
                   decodedTiles.contains(CellCoord{7, 7}));

    // 所有相邻 tile 边界高度逐位一致（横缝 + 纵缝 + 四角共享点）。
    bool seamsOk = true;
    for (int y = -8; y <= 7 && seamsOk; ++y) {
        for (int x = -8; x <= 7 && seamsOk; ++x) {
            const auto it = decodedTiles.find(CellCoord{x, y});
            if (it == decodedTiles.end()) {
                seamsOk = false;
                break;
            }
            const TerrainTileData& tile = it->second;
            if (x < 7) {
                const TerrainTileData& right = decodedTiles.at(CellCoord{x + 1, y});
                for (int row = 0; row < kTerrainTileGrid; ++row) {
                    if (!SameFloatBits(
                            tile.heights[static_cast<std::size_t>(row) * kTerrainTileGrid + 16u],
                            right.heights[static_cast<std::size_t>(row) * kTerrainTileGrid])) {
                        seamsOk = false;
                        break;
                    }
                }
            }
            if (y < 7) {
                const TerrainTileData& down = decodedTiles.at(CellCoord{x, y + 1});
                for (int col = 0; col < kTerrainTileGrid; ++col) {
                    if (!SameFloatBits(
                            tile.heights[16u * kTerrainTileGrid + static_cast<std::size_t>(col)],
                            down.heights[static_cast<std::size_t>(col)])) {
                        seamsOk = false;
                        break;
                    }
                }
            }
        }
    }
    ET_CHECK(t, seamsOk);

    // 目标已存在时拒绝覆盖；缺失/非 16bit 图像失败且给出 error。
    std::string guardError;
    ET_CHECK(t, !GenerateWorldFromHeightmap("textures/terrain/heightmap_256.png", "heightmap_test",
                                            kTempDir, options, nullptr, &guardError));
    ET_CHECK(t, !guardError.empty());
    std::string badError;
    ET_CHECK(t, !GenerateWorldFromHeightmap("textures/terrain/__missing__.png", "bad_missing",
                                            kTempDir, options, nullptr, &badError));
    ET_CHECK(t, !badError.empty());
    badError.clear();
    ET_CHECK(t, !GenerateWorldFromHeightmap("textures/terrain/checker_a.png", "bad_8bit", kTempDir,
                                            options, nullptr, &badError));
    ET_CHECK(t, !badError.empty());

    // 流送打开：居中锚点挂载 cell(0,0)，材质/权重/层信息同步到 MeshRenderer。
    {
        StreamConfig streamCfg;
        streamCfg.loadRadius = 0;
        streamCfg.unloadRadius = 0;
        streamCfg.unloadDelaySec = 0.0f;
        Scene scene("heightmap_stream");
        WorldHost host(streamCfg);
        ET_CHECK(t, host.Open(kTempDir + "/heightmap_test.world", scene, nullptr));
        ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
        const CellCoord cell{0, 0};
        const TerrainTileData* tile = host.TerrainOf(cell);
        ET_CHECK(t, tile != nullptr);
        if (tile != nullptr) {
            ET_CHECK(t, *tile == decodedTiles.at(cell));
            ET_CHECK(t, RendererMatchesTile(FindByName(scene, "terrain_0_0"), *tile));
        }
        host.Close();
    }

    CleanTempDir();
}

// ---- M17.5 世界地形碰撞接线与播放生命周期 --------------------------------------

void TestTerrainPhysicsCollision(TestContext& t) {
    CleanTempDir();
    std::string error;
    WorldPackStats packStats;
    ET_CHECK(t, PackSceneFileToWorld("scenes/demo_lighting.scene", "terrain_phys", kTempDir,
                                     &packStats, &error, true));
    ET_CHECK(t, error.empty());
    ET_CHECK(t, packStats.terrainCells == 16);
    const std::string indexPath = kTempDir + "/terrain_phys.world";

    Scene scene("terrain_phys");
    WorldHost host;
    ET_CHECK(t, host.Open(indexPath, scene, nullptr));
    ET_CHECK(t, Settle(host, glm::vec3{0.0f, 0.0f, 0.0f}));
    ET_CHECK(t, host.TerrainCells().size() == 16u);

    TerrainSystem terrain;
    terrain.Bind(host, scene, nullptr);

    // 编辑态内部地形实体默认无碰撞体。
    bool noPreColliders = true;
    for (const CellCoord& coord : host.TerrainCells()) {
        Entity* entity = scene.Find(terrain.TerrainEntityOf(coord));
        if (entity != nullptr && entity->Get<Collider3D>() != nullptr) {
            noPreColliders = false;
        }
    }
    ET_CHECK(t, noPreColliders);

    // SyncTerrainColliders：每个驻留 tile 挂接全分辨率 concave_mesh（世界坐标）。
    ET_CHECK(t, terrain.SyncTerrainColliders() == 16);
    bool colliderDataOk = true;
    for (const CellCoord& coord : host.TerrainCells()) {
        const TerrainTileData* tile = host.TerrainOf(coord);
        Entity* entity = scene.Find(terrain.TerrainEntityOf(coord));
        Collider3D* collider = entity != nullptr ? entity->Get<Collider3D>() : nullptr;
        if (tile == nullptr || collider == nullptr) {
            colliderDataOk = false;
            continue;
        }
        const TerrainCollisionMesh expected = BuildTerrainCollisionMesh(*tile);
        if (collider->shape != ShapeType3D::ConcaveMesh || collider->isTrigger ||
            collider->offset != glm::vec3{0.0f, 0.0f, 0.0f} ||
            collider->rotation != glm::quat{1.0f, 0.0f, 0.0f, 0.0f} ||
            collider->meshVertices != expected.vertices ||
            collider->meshIndices != expected.indices ||
            collider->meshVertices.size() != kTerrainTileVertices ||
            collider->meshIndices.size() != 512u * 3u) {
            colliderDataOk = false;
        }
    }
    ET_CHECK(t, colliderDataOk);

    // 幂等：同数据不重写；被篡改后同步会修复。
    Entity* centerEntity = scene.Find(terrain.TerrainEntityOf(CellCoord{0, 0}));
    Collider3D* centerCollider =
        centerEntity != nullptr ? centerEntity->Get<Collider3D>() : nullptr;
    ET_CHECK(t, centerCollider != nullptr);
    const glm::vec3* storedVertexData =
        centerCollider != nullptr ? centerCollider->meshVertices.data() : nullptr;
    ET_CHECK(t, terrain.SyncTerrainColliders() == 16);
    if (centerCollider != nullptr) {
        ET_CHECK(t, centerCollider->meshVertices.data() == storedVertexData);
        centerCollider->shape = ShapeType3D::Box;
        centerCollider->meshVertices.clear();
        centerCollider->meshIndices.clear();
    }
    ET_CHECK(t, terrain.SyncTerrainColliders() == 16);
    ET_CHECK(t, centerCollider != nullptr &&
                   centerCollider->shape == ShapeType3D::ConcaveMesh &&
                   centerCollider->meshVertices.size() == kTerrainTileVertices &&
                   centerCollider->meshIndices.size() == 512u * 3u);

    // 上面的编辑态挂接/修复仅用于验证同步语义；真实播放入口在快照之后才挂碰撞，
    // 这里先清掉编辑态测试 collider，保证播放快照不含大网格。
    for (const CellCoord& coord : host.TerrainCells()) {
        Entity* entity = scene.Find(terrain.TerrainEntityOf(coord));
        if (entity != nullptr) {
            entity->Remove<Collider3D>();
        }
    }

    // 播放入口：快照之后挂碰撞；播放中 Box 从地形 +5 m 落到地形上停住。
    float groundY = 0.0f;
    ET_CHECK(t, terrain.SampleHeight(2.0f, 2.0f, groundY));
    Entity& cube = scene.CreateEntity("DropCube");
    cube.transform.SetLocalPosition(glm::vec3{2.0f, groundY + 5.0f, 2.0f});
    auto& cubeBody = cube.Add<Rigidbody3D>();
    cubeBody.type = Rigidbody3D::Type::Dynamic;
    cubeBody.gravityScale = 1.0f;
    auto& cubeCollider = cube.Add<Collider3D>();
    cubeCollider.shape = ShapeType3D::Box;
    cubeCollider.size = glm::vec3{0.8f, 0.8f, 0.8f};
    cubeCollider.friction = 0.5f;
    cubeCollider.restitution = 0.05f;
    cubeCollider.density = 1.0f;

    Selection selection;
    UndoStack undo;
    PlayModeController play;
    ET_CHECK(t, play.Play(scene, selection, undo));
    host.SetFrozen(true);
    host.SyncSelectionPins(selection.All());

    PhysicsSettings3D settings{};
    settings.fixedDt = 1.0f / 60.0f;
    settings.maxSubSteps = 5;
    auto physicsWorld = CreatePhysicsWorld3D(settings);
    ET_CHECK(t, physicsWorld != nullptr);
    auto characterBridge =
        physicsWorld != nullptr ? CreatePhysicsCharacterBridge3D(physicsWorld.get()) : nullptr;
    ET_CHECK(t, characterBridge != nullptr);
    std::unique_ptr<PhysicsSystem3D> physicsSystem;
    if (physicsWorld != nullptr) {
        physicsSystem = std::make_unique<PhysicsSystem3D>(physicsWorld.get(), settings,
                                                          characterBridge.get());
        scene.AddPhysicsSystem(physicsSystem.get());
    }
    // 快照之后再挂地形碰撞（与 EditorActions::PlayStart 一致）。
    ET_CHECK(t, terrain.SyncTerrainColliders() == 16);

    float yAt240 = 0.0f;
    for (int i = 0; i < 300; ++i) {
        scene.Update(1.0f / 60.0f);
        if (i == 239) {
            Entity* cubePlaying = FindByName(scene, "DropCube");
            if (cubePlaying != nullptr) {
                yAt240 = cubePlaying->transform.WorldPosition3D().y;
            }
        }
    }
    ET_CHECK(t, physicsSystem != nullptr && physicsSystem->BindingCount() == 17u);
    Entity* cubePlaying = FindByName(scene, "DropCube");
    ET_CHECK(t, cubePlaying != nullptr);
    if (cubePlaying != nullptr) {
        const glm::vec3 pos = cubePlaying->transform.WorldPosition3D();
        ET_CHECK(t, pos.y > groundY + 0.25f && pos.y < groundY + 0.60f);
        ET_CHECK(t, std::abs(pos.x - 2.0f) < 0.5f && std::abs(pos.z - 2.0f) < 0.5f);
        ET_CHECK(t, std::abs(pos.y - yAt240) < 0.05f);
        std::printf("[WorldEditSelfTest] M17.5 terrain drop: groundY=%.3f finalCubeY=%.3f\n",
                    groundY, pos.y);
    }

    // 停止：整场还原播放前快照 → 运行时地形碰撞自动清除。
    ET_CHECK(t, play.Stop(scene, nullptr, selection, undo));
    if (physicsSystem != nullptr) {
        scene.RemovePhysicsSystem(physicsSystem.get());
    }
    physicsSystem.reset();
    characterBridge.reset();
    physicsWorld.reset();
    host.SetFrozen(false);
    host.OnSceneRebuilt();
    host.SyncSelectionPins(selection.All());

    ET_CHECK(t, host.TerrainCells().size() == 16u);
    bool collidersCleared = true;
    for (const CellCoord& coord : host.TerrainCells()) {
        Entity* entity = scene.Find(terrain.TerrainEntityOf(coord));
        if (entity != nullptr && entity->Get<Collider3D>() != nullptr) {
            collidersCleared = false;
        }
    }
    ET_CHECK(t, collidersCleared);
    ET_CHECK(t, terrain.SyncTerrainColliders() == 16);

    terrain.Unbind();
    host.Close();
    CleanTempDir();
}

int RunWorldEditSelfTest() {
    g_EditSinkErrors = 0;
    g_EditSinkWarns = 0;
    Log::AddSink(&EditSelfTestSink, nullptr);
    TestContext t;
    TestPackDemoModels(t);
    TestPackHierarchyCrossCell(t);
    TestDirtySaveRoundTrip(t);
    TestOnSceneRebuilt(t);
    TestPlayRoundTrip(t);
    TestSelectionPinAndDirtyNoUnload(t);
    TestSettingsWorldRoundTrip(t);
    TestSettingsTerrainRoundTrip(t);
    TestChinesePathWorldRoundTrip(t);
    TestWorldStreamConfigLive(t);
    TestWorldReportConsistency(t);
    TestTerrainV1PackageCompat(t);
    TestTerrainDirtySave(t);
    TestTerrainSystemLod(t);
    TestTerrainEditBrushUndo(t);
    TestTerrainEditStreamingCoverage(t);
    TestTerrainPaintLayerWeights(t);
    TestHeightmapImportWorld(t);
    TestTerrainPhysicsCollision(t);
    Log::RemoveSink(&EditSelfTestSink, nullptr);
    std::printf("[WorldEditSelfTest] Pack/Save/Rebuild/Play/Pin/Terrain checks=%d failures=%d\n",
                t.checks, t.failures);
    std::printf("[WorldEditSelfTest] %s\n", t.failures == 0 ? "PASS" : "FAIL");
    return t.failures;
}

} // namespace gs::editor
