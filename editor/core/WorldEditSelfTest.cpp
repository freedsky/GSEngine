#include "editor/core/WorldEditSelfTest.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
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
#include "editor/core/PlayModeController.h"
#include "editor/core/Selection.h"
#include "editor/core/UndoStack.h"
#include "editor/core/WorldFileService.h"
#include "editor/core/WorldReport.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/StreamScheduler.h"
#include "foundation/World/WorldIndex.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/World/WorldHost.h"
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
    TestChinesePathWorldRoundTrip(t);
    TestWorldStreamConfigLive(t);
    TestWorldReportConsistency(t);
    Log::RemoveSink(&EditSelfTestSink, nullptr);
    std::printf("[WorldEditSelfTest] Pack/Save/Rebuild/Play/Pin checks=%d failures=%d\n", t.checks,
                t.failures);
    std::printf("[WorldEditSelfTest] %s\n", t.failures == 0 ? "PASS" : "FAIL");
    return t.failures;
}

} // namespace gs::editor
