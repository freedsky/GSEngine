#include "editor/core/TerrainR2SelfTest.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "editor/core/EditorSettings.h"
#include "editor/core/SceneCommands.h"
#include "editor/core/ScenePicking.h"
#include "editor/core/TerrainEdit.h"
#include "editor/core/TerrainSceneTools.h"
#include "editor/core/UndoStack.h"
#include "editor/core/WorldFileService.h"
#include "editor/ui/SceneViewPanel.h"
#include "foundation/Terrain/TerrainLod.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/WorldIndex.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/Terrain/Terrain.h"
#include "framework/Terrain/TerrainDataAsset.h"
#include "framework/Terrain/TerrainSystem.h"
#include "framework/World/WorldHost.h"
#include "framework/physics/Collider3D.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

struct TestContext {
    int checks = 0;
    int failures = 0;
    void check(bool ok, const char* what, int line) {
        ++checks;
        if (!ok) {
            ++failures;
            std::printf("[TerrainR2SelfTest] FAIL (line %d): %s\n", line, what);
        }
    }
};

// 普通函数而非宏：CellCoord{a, b} 这类大括号字面量含逗号，函数调用解析器能正确处理。
void Check(TestContext& t, bool ok, const char* what, int line) {
    t.check(ok, what, line);
}

std::filesystem::path TempRoot(const char* name) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "gs_r2_selftest" / name;
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    return root;
}

std::string ForwardSlashes(std::string text) {
    for (char& ch : text) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    return text;
}

std::string ReadAll(const std::string& path) {
    const auto bytes = FileSystem::ReadBinary(path);
    if (!bytes.has_value()) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

std::vector<Entity*> ChunkEntities(Scene& scene) {
    std::vector<Entity*> out;
    scene.ForEachEntity([&out](Entity& entity) {
        if (entity.tag == "terrain_chunk") {
            out.push_back(&entity);
        }
    });
    return out;
}

Entity* FindFirstTerrainEntity(Scene& scene) {
    Entity* found = nullptr;
    scene.ForEachEntity([&found](Entity& entity) {
        if (found == nullptr && entity.Get<Terrain>() != nullptr) {
            found = &entity;
        }
    });
    return found;
}

bool Settle(TerrainSystem& system, const glm::vec3& cameraPos, int maxFrames = 600) {
    int settledStreak = 0;
    for (int i = 0; i < maxFrames; ++i) {
        system.Update(1.0f / 60.0f, cameraPos);
        if (system.IsSettled()) {
            ++settledStreak;
            if (settledStreak >= 2) {
                return true;
            }
        } else {
            settledStreak = 0;
            // 让后台 worker 线程有机会跑：纯空转在 Release 下可能先于 IO 完成跑满帧数。
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    const auto& s = system.Stats();
    std::printf("[TerrainR2SelfTest] settle 未收敛: res=%d total=%d pendRe=%d pendLoad=%d "
                "inFlight=%d jobs=%zu loaded=%zu unloaded=%zu\n",
                s.residentTiles, s.totalTiles, s.pendingRebuilds, s.pendingLoads,
                s.inFlightRebuilds, system.TestOnlyJobCount(), s.loadedTiles, s.unloadedTiles);
    return false;
}

Entity& AddTerrainEntity(Scene& scene, const std::string& assetDir, CellCoord tileMin,
                         CellCoord tileMax, CellCoord gridOffset = {}) {
    Entity& entity = scene.CreateEntity("terrain_entity", "terrain");
    entity.transform.SetLocalPosition(glm::vec3{static_cast<float>(gridOffset.x) * kWorldCellSize,
                                                0.0f,
                                                static_cast<float>(gridOffset.y) * kWorldCellSize});
    Terrain& terrain = entity.Add<Terrain>();
    terrain.assetPath = assetDir;
    terrain.tileMin = tileMin;
    terrain.tileMax = tileMax;
    terrain.gridOffset = gridOffset;
    return entity;
}

void TestTerrainComponentJson(TestContext& t) {
    Terrain t0;
    t0.assetPath = "terrains/demo";
    t0.tileMin = CellCoord{-1, -2};
    t0.tileMax = CellCoord{3, 4};
    t0.gridOffset = CellCoord{2, -1};
    nlohmann::json json;
    t0.ToJson(json);
    Check(t, json.value("asset", "") == "terrains/demo", "组件 ToJson asset", __LINE__);
    Check(t, json["min"] == nlohmann::json::array({-1, -2}), "组件 ToJson min", __LINE__);
    Check(t, json["max"] == nlohmann::json::array({3, 4}), "组件 ToJson max", __LINE__);
    Check(t, json["off"] == nlohmann::json::array({2, -1}), "组件 ToJson off", __LINE__);

    Terrain t1;
    Check(t, t1.FromJson(json), "组件 FromJson 合法数据", __LINE__);
    Check(t, t1.assetPath == t0.assetPath && t1.tileMin == t0.tileMin &&
                 t1.tileMax == t0.tileMax && t1.gridOffset == t0.gridOffset,
          "组件 FromJson 逐字段往返", __LINE__);
    Check(t, t1.TilesX() == 5 && t1.TilesY() == 7 && t1.TileCount() == 35, "组件矩形计数",
          __LINE__);

    nlohmann::json onlyMin;
    onlyMin["asset"] = "terrains/x";
    onlyMin["min"] = nlohmann::json::array({1, 2});
    Terrain t2;
    Check(t, t2.FromJson(onlyMin), "组件 FromJson 仅 min", __LINE__);
    Check(t, t2.tileMax == CellCoord{1, 2}, "组件 FromJson 缺 max 取 min", __LINE__);

    nlohmann::json bad1;
    Terrain t3;
    Check(t, !t3.FromJson(bad1), "组件 FromJson 拒绝空 asset", __LINE__);
    nlohmann::json bad2;
    bad2["asset"] = "../evil";
    Check(t, !t3.FromJson(bad2), "组件 FromJson 拒绝 .. 路径", __LINE__);

    Scene scene;
    AddTerrainEntity(scene, "terrains/demo", CellCoord{-1, -2}, CellCoord{3, 4}, CellCoord{2, -1});
    const std::string text = SceneSerializer::SaveToString(scene);
    Check(t, text.find("Terrain") != std::string::npos, "场景 JSON 含 Terrain 组件", __LINE__);
    Check(t, text.find("terrains/demo") != std::string::npos, "场景 JSON 存资产引用", __LINE__);
    Check(t, text.find("heights") == std::string::npos, "场景 JSON 不存高度本体", __LINE__);
    Scene loaded;
    std::string error;
    Check(t, SceneSerializer::LoadFromString(loaded, text, &error), "含 Terrain 场景读回", __LINE__);
    Entity* found = FindFirstTerrainEntity(loaded);
    Check(t, found != nullptr, "读回后找到 Terrain 组件", __LINE__);
    if (found != nullptr) {
        const Terrain* component = found->Get<Terrain>();
        Check(t, component->assetPath == "terrains/demo" &&
                     component->tileMin == CellCoord{-1, -2} &&
                     component->tileMax == CellCoord{3, 4} &&
                     component->gridOffset == CellCoord{2, -1},
              "读回 Terrain 字段一致", __LINE__);
    }

    Scene plain;
    Entity& plainEntity = plain.CreateEntity("cube", "prop");
    (void)plainEntity.Add<MeshRenderer>();
    const std::string plainText = SceneSerializer::SaveToString(plain);
    Check(t, plainText.find("Terrain") == std::string::npos, "旧场景不写 Terrain 字段", __LINE__);
}

void TestTerrainDataAsset(TestContext& t) {
    const std::filesystem::path root = TempRoot("asset");
    const std::string dir = (root / "flat").string();
    std::string error;
    Check(t, TerrainDataAsset::Create(dir, "flat", CellCoord{-1, -1}, CellCoord{2, 1}, 2.5f,
                                      &error),
          "Create 4x3 平地资产", __LINE__);
    Check(t, !TerrainDataAsset::Create(dir, "flat", CellCoord{-1, -1}, CellCoord{2, 1}, 2.5f,
                                       &error),
          "Create 已存在目录失败", __LINE__);

    TerrainDataAsset asset;
    Check(t, asset.Load(dir, &error), "Load 资产", __LINE__);
    Check(t, asset.TileCount() == 12, "TileCount == 12", __LINE__);
    Check(t, asset.AllTiles().size() == 12, "AllTiles == 12", __LINE__);
    for (const CellCoord& cell : asset.AllTiles()) {
        const TerrainTileData* tile = asset.Tile(cell);
        Check(t, tile != nullptr && tile->cell == cell, "懒读 tile cell 一致", __LINE__);
        if (tile != nullptr) {
            bool flat = true;
            for (float h : tile->heights) {
                flat = flat && std::fabs(h - 2.5f) < 1.0e-6f;
            }
            Check(t, flat, "平地高度 == fillHeight", __LINE__);
        }
    }
    Check(t, asset.Tile(CellCoord{9, 9}) == nullptr, "越界 tile 返回空", __LINE__);
    Check(t, asset.Tile(CellCoord{3, 1}) == nullptr, "范围外 tile 返回空", __LINE__);

    const std::string bin0 = TerrainDataAsset::TileBinPath(dir, CellCoord{0, 0});
    const std::string bytesBefore = ReadAll(bin0);
    Check(t, !bytesBefore.empty(), "tile bin 非空", __LINE__);

    const std::string bin1 = TerrainDataAsset::TileBinPath(dir, CellCoord{1, 0});
    const std::string bin1Before = ReadAll(bin1);
    const auto mtime1Before = FileSystem::LastWriteTime(bin1);
    TerrainTileData* edited = asset.Edit(CellCoord{0, 0});
    Check(t, edited != nullptr, "Edit 返回可写 tile", __LINE__);
    if (edited != nullptr) {
        edited->heights[0] = 7.25f;
    }
    Check(t, asset.IsTileDirty(CellCoord{0, 0}), "Edit 标脏", __LINE__);
    Check(t, asset.DirtyCount() == 1, "仅 1 个脏 tile", __LINE__);
    Check(t, asset.SaveDirty(&error), "SaveDirty 成功", __LINE__);
    Check(t, asset.DirtyCount() == 0, "SaveDirty 清脏", __LINE__);
    Check(t, ReadAll(bin1) == bin1Before, "未脏 tile 字节不变", __LINE__);
    Check(t, FileSystem::LastWriteTime(bin1) == mtime1Before, "未脏 tile mtime 不变", __LINE__);
    Check(t, ReadAll(bin0) != bytesBefore, "脏 tile 已重写", __LINE__);

    TerrainDataAsset reloaded;
    Check(t, reloaded.Load(dir, &error), "改后重新 Load", __LINE__);
    const TerrainTileData* tile0 = reloaded.Tile(CellCoord{0, 0});
    Check(t, tile0 != nullptr && std::fabs(tile0->heights[0] - 7.25f) < 1.0e-6f,
          "改后读回高度一致", __LINE__);

    const std::string dir2 = (root / "grow").string();
    Check(t, TerrainDataAsset::Create(dir2, "grow", CellCoord{0, 0}, CellCoord{0, 0}, 1.0f,
                                      &error),
          "Create 1x1", __LINE__);
    TerrainDataAsset grow;
    Check(t, grow.Load(dir2, &error), "Load grow", __LINE__);
    if (TerrainTileData* e = grow.Edit(CellCoord{0, 0})) {
        e->heights[5] = 4.5f;
    }
    Check(t, grow.SaveDirty(&error), "grow SaveDirty", __LINE__);
    Check(t, grow.EnsureRange(CellCoord{-1, -1}, CellCoord{1, 1}, 0.5f), "EnsureRange 扩到 3x3",
          __LINE__);
    Check(t, grow.Meta().tileMin == CellCoord{-1, -1} && grow.Meta().tileMax == CellCoord{1, 1},
          "EnsureRange 更新 meta", __LINE__);
    Check(t, grow.DirtyCount() == 8, "EnsureRange 新 tile 标脏", __LINE__);
    const TerrainTileData* grew0 = grow.Tile(CellCoord{0, 0});
    Check(t, grew0 != nullptr && std::fabs(grew0->heights[5] - 4.5f) < 1.0e-6f,
          "EnsureRange 保留已有内容", __LINE__);
    const TerrainTileData* grewNew = grow.Tile(CellCoord{-1, -1});
    Check(t, grewNew != nullptr && std::fabs(grewNew->heights[0] - 0.5f) < 1.0e-6f,
          "EnsureRange 新 tile 平地填充", __LINE__);
    Check(t, grow.SaveDirty(&error), "grow SaveDirty", __LINE__);
    Check(t, grow.HasTileFile(CellCoord{-1, -1}), "新 tile 文件落盘", __LINE__);

    // 单轴上限（kTerrainMaxTilesPerAxis）：Create / EnsureRange 超限拒绝且不改 meta、不留半成品。
    const std::string overDir = (root / "over").string();
    Check(t, !TerrainDataAsset::Create(overDir, "over", CellCoord{0, 0},
                                       CellCoord{kTerrainMaxTilesPerAxis, 0}, 0.0f, &error),
          "Create 超单轴上限拒绝", __LINE__);
    std::error_code overEc;
    Check(t, !std::filesystem::exists(overDir + "/terrain.json", overEc),
          "Create 超限失败不写 terrain.json", __LINE__);
    Check(t, !grow.EnsureRange(CellCoord{-1, -1}, CellCoord{kTerrainMaxTilesPerAxis - 1, 1}, 0.5f),
          "EnsureRange 超单轴上限拒绝", __LINE__);
    Check(t, grow.Meta().tileMin == CellCoord{-1, -1} && grow.Meta().tileMax == CellCoord{1, 1},
          "EnsureRange 超限拒绝后 meta 不变", __LINE__);
    Check(t, TerrainDataAsset::Create(overDir, "over", CellCoord{0, 0},
                                      CellCoord{kTerrainMaxTilesPerAxis - 1, 0}, 0.0f, &error),
          "Create 恰达单轴上限允许", __LINE__);

    const std::string badJsonDir = (root / "badjson").string();
    std::filesystem::create_directories(badJsonDir);
    (void)FileSystem::WriteText(TerrainDataAsset::TileBinPath(badJsonDir, CellCoord{0, 0}), "x");
    (void)FileSystem::WriteText(badJsonDir + "/terrain.json", "{ not json");
    TerrainDataAsset bad;
    Check(t, !bad.Load(badJsonDir, &error), "坏 terrain.json 拒载", __LINE__);
    Check(t, !bad.IsLoaded(), "坏 json 后未加载", __LINE__);

    const std::string badBinDir = (root / "badbin").string();
    Check(t, TerrainDataAsset::Create(badBinDir, "badbin", CellCoord{0, 0}, CellCoord{1, 0}, 0.0f,
                                      &error),
          "Create badbin 资产", __LINE__);
    (void)FileSystem::WriteText(TerrainDataAsset::TileBinPath(badBinDir, CellCoord{1, 0}),
                                "not a tile");
    TerrainDataAsset badBin;
    Check(t, badBin.Load(badBinDir, &error), "坏 bin 不影响资产 Load", __LINE__);
    Check(t, badBin.Tile(CellCoord{1, 0}) == nullptr, "坏 bin tile 返回空且不崩", __LINE__);
    Check(t, badBin.Tile(CellCoord{0, 0}) != nullptr, "好 bin 仍可读", __LINE__);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

void TestComponentSystemFullResident(TestContext& t) {
    const std::filesystem::path root = TempRoot("sys");
    const std::string dir = (root / "small").string();
    std::string error;
    Check(t, TerrainDataAsset::Create(dir, "small", CellCoord{0, 0}, CellCoord{1, 0}, 0.0f,
                                      &error),
          "Create 2x1 资产", __LINE__);

    Scene scene;
    Entity& terrainEntity =
        AddTerrainEntity(scene, dir, CellCoord{0, 0}, CellCoord{1, 0}, CellCoord{0, 0});
    const EntityId terrainId = terrainEntity.id;

    TerrainSystem system;
    system.SetStreamingEnabled(false);
    system.Bind(scene, nullptr);
    Check(t, system.IsBound(), "Bind 组件模式", __LINE__);
    Check(t, Settle(system, glm::vec3{8.0f, 5.0f, 8.0f}), "流送关应收敛", __LINE__);
    const auto& stats = system.Stats();
    Check(t, stats.terrainCount == 1, "terrainCount == 1", __LINE__);
    Check(t, stats.totalTiles == 2, "totalTiles == 2", __LINE__);
    Check(t, stats.residentTiles == 2, "全驻留 residentTiles == 2", __LINE__);
    Check(t, stats.lodCounts[0] + stats.lodCounts[1] + stats.lodCounts[2] == 2,
          "lodCounts 合计 == 2", __LINE__);
    Check(t, stats.pendingLoads == 0 && stats.pendingRebuilds == 0, "收敛后无待办", __LINE__);

    const std::vector<Entity*> chunks = ChunkEntities(scene);
    Check(t, chunks.size() == 2, "生成 2 个 terrain_chunk 内部实体", __LINE__);
    const EntityId chunk00 = system.ChunkEntityOf(CellCoord{0, 0});
    const EntityId chunk10 = system.ChunkEntityOf(CellCoord{1, 0});
    Check(t, !chunk00.IsNull() && !chunk10.IsNull() && chunk00 != chunk10,
          "ChunkEntityOf 命中两个 chunk", __LINE__);
    if (Entity* chunk = scene.Find(chunk00)) {
        Check(t, chunk->tag == "terrain_chunk", "chunk tag", __LINE__);
        Check(t, chunk->uid == 0, "chunk uid == 0", __LINE__);
        Check(t, chunk->transform.GetParent() == &terrainEntity.transform, "chunk 挂在地形实体下",
              __LINE__);
    }
    const std::string text = SceneSerializer::SaveToString(scene);
    Check(t, text.find("terrain_chunk") == std::string::npos, "chunk 不进场景 JSON", __LINE__);

    float height = -1.0f;
    const Terrain* component = scene.Find(terrainId)->Get<Terrain>();
    Check(t, system.SampleHeight(3.5f, 4.5f, height) && std::fabs(height) < 1.0e-6f,
          "SampleHeight 命中", __LINE__);
    Check(t, component->SampleHeight(3.5f, 4.5f, height), "Terrain 组件转发 SampleHeight",
          __LINE__);
    Check(t, component->IsResident(CellCoord{1, 0}), "Terrain 组件 IsResident", __LINE__);
    Check(t, !component->IsResident(CellCoord{2, 0}), "越界 tile 非驻留", __LINE__);

    gs::TerrainRayHit hit;
    Check(t, system.Raycast(glm::vec3{20.0f, 10.0f, 8.0f}, glm::vec3{0.0f, -1.0f, 0.0f}, hit),
          "Raycast 命中", __LINE__);
    Check(t, hit.hit && hit.cell == CellCoord{1, 0} && hit.terrainEntity == terrainId &&
                 std::fabs(hit.point.y) < 1.0e-4f,
          "Raycast 字段（cell/entity/point）", __LINE__);

    system.SetActiveTerrain(terrainId);
    Check(t, system.ActiveTerrain() == component && system.ActiveAsset() != nullptr,
          "活动地形/资产绑定", __LINE__);
    std::vector<CellCoord> resident;
    std::vector<CellCoord> missing;
    system.GatherBrushCells(8.0f, 8.0f, 3.0f, resident, missing);
    Check(t, !resident.empty() && resident.front() == CellCoord{0, 0}, "GatherBrushCells 命中 tile",
          __LINE__);
    bool allInRange = true;
    for (const CellCoord& cell : missing) {
        allInRange = allInRange && !(cell.x >= 0 && cell.x <= 1 && cell.y == 0);
    }
    Check(t, allInRange, "GatherBrushCells 越界进 missing 不倒挂 resident", __LINE__);

    const int synced = system.SyncTerrainColliders();
    Check(t, synced == 2, "SyncTerrainColliders 同步 2 块", __LINE__);
    Entity* chunkEntity = scene.Find(chunk00);
    Check(t, chunkEntity != nullptr && chunkEntity->Get<Collider3D>() != nullptr,
          "chunk 挂 Collider3D", __LINE__);
    if (chunkEntity != nullptr) {
        const Collider3D* collider = chunkEntity->Get<Collider3D>();
        Check(t, collider != nullptr && collider->shape == ShapeType3D::ConcaveMesh,
              "Collider3D 为凹网格", __LINE__);
    }

    TerrainTileData* tile = system.EditActiveTile(CellCoord{0, 0});
    Check(t, tile != nullptr, "EditActiveTile 返回可写 tile", __LINE__);
    if (tile != nullptr) {
        for (float& h : tile->heights) {
            h = 1.5f;
        }
    }
    system.Invalidate(CellCoord{0, 0});
    Check(t, Settle(system, glm::vec3{8.0f, 5.0f, 8.0f}), "编辑后收敛", __LINE__);
    Check(t, system.SampleHeight(2.0f, 2.0f, height) && std::fabs(height - 1.5f) < 1.0e-4f,
          "编辑后 SampleHeight 新高度", __LINE__);
    Check(t, system.DirtyTileCount() == 1, "编辑后 1 个脏 tile", __LINE__);
    Check(t, system.SaveDirtyAssets(&error), "SaveDirtyAssets 成功", __LINE__);
    Check(t, system.DirtyTileCount() == 0, "SaveDirtyAssets 清脏", __LINE__);
    TerrainDataAsset checkAsset;
    Check(t, checkAsset.Load(dir, &error), "保存后重新读资产", __LINE__);
    const TerrainTileData* savedTile = checkAsset.Tile(CellCoord{0, 0});
    Check(t, savedTile != nullptr && std::fabs(savedTile->heights[0] - 1.5f) < 1.0e-6f,
          "编辑结果已落盘", __LINE__);

    if (savedTile != nullptr) {
        TerrainTileData restored = *savedTile;
        restored.heights[0] = 0.25f;
        Check(t, system.WriteTile(terrainId, CellCoord{0, 0}, restored, true), "WriteTile 成功",
              __LINE__);
        Check(t, Settle(system, glm::vec3{8.0f, 5.0f, 8.0f}), "WriteTile 后收敛", __LINE__);
        Check(t, system.SampleHeight(0.0f, 0.0f, height) && std::fabs(height - 0.25f) < 1.0e-4f,
              "WriteTile 后高度更新", __LINE__);
        (void)system.SaveDirtyAssets(&error);
    }

    system.Unbind();
    scene.FlushPendingDestroy();
    Check(t, !system.IsBound(), "Unbind 后未绑定", __LINE__);
    Check(t, ChunkEntities(scene).empty(), "Unbind 清理全部 chunk 实体", __LINE__);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

void TestComponentSystemOffsetAndStreaming(TestContext& t) {
    const std::filesystem::path root = TempRoot("stream");
    const std::string dir = (root / "grid").string();
    std::string error;
    Check(t, TerrainDataAsset::Create(dir, "grid", CellCoord{-2, -2}, CellCoord{1, 1}, 0.0f,
                                      &error),
          "Create 4x4 资产", __LINE__);

    Terrain a;
    a.tileMin = CellCoord{0, 0};
    a.tileMax = CellCoord{0, 0};
    const glm::vec3 origin0 = a.TileWorldOrigin(CellCoord{0, 0});
    const glm::vec3 originRef = CellOrigin(CellCoord{0, 0});
    Check(t, origin0 == originRef, "offset=0 时 TileWorldOrigin == CellOrigin", __LINE__);
    const CellCoord back0 = a.WorldToTileCell(15.5f, -0.5f);
    Check(t, back0 == WorldToCell(15.5f, -0.5f), "offset=0 时反算 == WorldToCell", __LINE__);
    a.gridOffset = CellCoord{2, -1};
    const glm::vec3 origin2 = a.TileWorldOrigin(CellCoord{1, 1});
    Check(t, origin2 == CellOrigin(CellCoord{3, 0}), "offset!=(0,0) 时正算 = CellOrigin(cell+off)",
          __LINE__);
    const CellCoord back2 = a.WorldToTileCell(origin2.x + 1.5f, origin2.z + 2.5f);
    Check(t, back2 == CellCoord{1, 1}, "offset!=(0,0) 时正反映射往返一致", __LINE__);

    {
        Scene scene;
        Entity& terrainEntity =
            AddTerrainEntity(scene, dir, CellCoord{0, 0}, CellCoord{0, 0}, CellCoord{2, 0});
        TerrainSystem system;
        system.SetStreamingEnabled(false);
        system.Bind(scene, nullptr);
        Check(t, Settle(system, glm::vec3{40.0f, 5.0f, 8.0f}), "offset 场景收敛", __LINE__);
        const EntityId chunk = system.ChunkEntityOf(CellCoord{2, 0});
        Check(t, !chunk.IsNull(), "offset chunk 位于世界格 (2,0)", __LINE__);
        float height = -1.0f;
        Check(t, system.SampleHeight(33.5f, 4.5f, height), "offset SampleHeight 命中世界坐标",
              __LINE__);
        gs::TerrainRayHit hit;
        Check(t, system.Raycast(glm::vec3{33.0f, 10.0f, 4.0f}, glm::vec3{0.0f, -1.0f, 0.0f}, hit),
              "offset Raycast 命中", __LINE__);
        Check(t, hit.hit && hit.cell == CellCoord{0, 0} && hit.worldCell == CellCoord{2, 0},
              "offset Raycast cell(资产格) 与 worldCell(世界格)", __LINE__);
        Entity* chunkEntity = scene.Find(chunk);
        Check(t, chunkEntity != nullptr &&
                     std::fabs(chunkEntity->transform.GetLocalPosition().x + 32.0f) < 1.0e-4f &&
                     std::fabs(chunkEntity->transform.GetLocalPosition().z) < 1.0e-4f,
              "offset chunk 局部位置抵消地形实体位移", __LINE__);
        Terrain* component = terrainEntity.Get<Terrain>();
        component->gridOffset = CellCoord{-1, 1};
        terrainEntity.transform.SetLocalPosition(glm::vec3{-16.0f, 0.0f, 16.0f});
        // gridOffset 变化由下一帧 Update 的绑定扫描自动检测（EraseTerrainTiles + 重建 chunk）。
        Check(t, Settle(system, glm::vec3{8.0f, 5.0f, 24.0f}), "平移后收敛", __LINE__);
        Check(t, !system.ChunkEntityOf(CellCoord{-1, 1}).IsNull(), "平移后新世界格 chunk 在位",
              __LINE__);
        Check(t, system.ChunkEntityOf(CellCoord{2, 0}).IsNull(), "平移后旧世界格 chunk 已不在",
              __LINE__);
        Check(t, system.SampleHeight(-15.5f, 17.5f, height), "平移后新世界坐标可采样", __LINE__);
        system.Unbind();
        scene.FlushPendingDestroy();
    }

    {
        Scene scene;
        AddTerrainEntity(scene, dir, CellCoord{-2, -2}, CellCoord{1, 1}, CellCoord{0, 0});
        TerrainSystem system;
        system.SetStreamingEnabled(true);
        TerrainStreamConfig cfg;
        cfg.loadRadiusTiles = 1;
        cfg.unloadRadiusTiles = 2;
        cfg.maxResidentTiles = 64;
        cfg.loadsPerFrame = 4;
        system.SetStreamConfig(cfg);
        system.Bind(scene, nullptr);
        Check(t, system.IsStreamingEnabled(), "流送开关为开", __LINE__);
        Check(t, Settle(system, glm::vec3{8.0f, 5.0f, 8.0f}, 1200), "流送收敛（锚点 (0,0)）",
              __LINE__);
        Check(t, system.Stats().residentTiles == 9, "环 1 内 3x3=9 块驻留", __LINE__);
        Check(t, system.Stats().totalTiles == 16, "totalTiles == 16", __LINE__);
        Check(t, system.Stats().ringTileCounts.count(0) == 1 &&
                     system.Stats().ringTileCounts.count(1) == 1,
              "ringTileCounts 含环 0/1", __LINE__);

        Check(t, Settle(system, glm::vec3{40.0f, 5.0f, 40.0f}, 1800), "流送收敛（锚点 (2,2)）",
              __LINE__);
        Check(t, system.Stats().residentTiles == 4, "新锚点卸载滞后环内 4 块驻留", __LINE__);
        Check(t, system.ChunkEntityOf(CellCoord{1, 1}) != EntityId{}, "tile(1,1) chunk 在位",
              __LINE__);
        Check(t, system.ChunkEntityOf(CellCoord{-1, -1}) == EntityId{}, "环外旧 tile(-1,-1) chunk 已卸载",
              __LINE__);
        system.Unbind();
        scene.FlushPendingDestroy();
    }

    {
        Scene scene;
        AddTerrainEntity(scene, dir, CellCoord{-2, -2}, CellCoord{1, 1}, CellCoord{0, 0});
        TerrainSystem system;
        system.SetStreamingEnabled(true);
        TerrainStreamConfig cfg;
        cfg.loadRadiusTiles = 4;
        cfg.unloadRadiusTiles = 4;
        cfg.maxResidentTiles = 5;
        cfg.loadsPerFrame = 2;
        system.SetStreamConfig(cfg);
        system.Bind(scene, nullptr);
        Check(t, Settle(system, glm::vec3{8.0f, 5.0f, 8.0f}, 1800), "LRU 场景收敛", __LINE__);
        Check(t, system.Stats().residentTiles <= 5, "驻留不超过 maxResidentTiles", __LINE__);
        system.Unbind();
        scene.FlushPendingDestroy();
    }

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}


// ---- R2.3.4 打包：Terrain 组件 → 资产复制/引用 + ENTITIES 段（不写 TERRAIN）---------

void TestWorldPackComponentTerrain(TestContext& t) {
    const std::filesystem::path root = TempRoot("pack");
    const std::string srcAsset = (root / "src_asset").string();
    std::string error;
    Check(t, TerrainDataAsset::Create(srcAsset, "src_asset", CellCoord{0, 0}, CellCoord{1, 1},
                                      2.5f, &error),
          "创建源地形资产 2x2", __LINE__);

    Scene scene("pack_src");
    Entity& box = scene.CreateEntity("Box");
    box.transform.SetLocalPosition(glm::vec3{3.0f, 0.0f, 4.0f});
    Entity& terrainEntity = AddTerrainEntity(scene, srcAsset, CellCoord{0, 0}, CellCoord{1, 1},
                                             CellCoord{0, 0});
    terrainEntity.name = "terrain_entity";

    const std::string outDir = (root / "world_out").string();
    WorldPackStats stats;
    Check(t, PackSceneToWorld(scene, "pack_world", outDir, &stats, &error, true),
          "组件地形打包成功", __LINE__);
    Check(t, error.empty(), "打包 error 为空", __LINE__);
    Check(t, stats.terrainCells == 0, "组件口径不写 TERRAIN 段", __LINE__);
    Check(t, stats.terrainEntities == 1, "统计 Terrain 实体 1 个", __LINE__);
    Check(t, stats.terrainAssetsCopied == 1 && stats.terrainAssetsReferenced == 0,
          "资源根外资产复制 1 份", __LINE__);
    Check(t, stats.entities == 2, "写入 2 个实体", __LINE__);
    Check(t, stats.cells == 64, "内容 2x2 + 外扩/补齐 → 8x8 共 64 cell", __LINE__);

    const std::string copiedDir = outDir + "/terrains/src_asset";
    Check(t, FileSystem::Exists(copiedDir + "/terrain.json"), "复制资产 terrain.json 存在",
          __LINE__);
    const auto srcBin = FileSystem::ReadBinary(srcAsset + "/c_0_0.bin");
    const auto dstBin = FileSystem::ReadBinary(copiedDir + "/c_0_0.bin");
    Check(t, srcBin.has_value() && dstBin.has_value() && *srcBin == *dstBin,
          "复制资产 bin 字节一致", __LINE__);
    Check(t, terrainEntity.Get<Terrain>()->assetPath == srcAsset, "打包后原场景 assetPath 复原",
          __LINE__);

    WorldIndex index;
    Check(t, WorldIndex::Load(outDir + "/pack_world.world", index, &error), "读打包清单", __LINE__);
    Check(t, index.CellCount() == 64, "清单 64 cell", __LINE__);
    bool anyTerrainSeg = false;
    bool terrainCompSeen = false;
    std::string packedAsset;
    for (const WorldCellEntry& entry : index.cells) {
        const auto bytes = FileSystem::ReadBinary(outDir + "/" + entry.package);
        if (!bytes.has_value()) {
            continue;
        }
        CellPackage pkg;
        if (!CellPackage::Decode(*bytes, pkg)) {
            continue;
        }
        if (pkg.Find(CellSegmentType::Terrain) != nullptr) {
            anyTerrainSeg = true;
        }
        const CellSegment* seg = pkg.Find(CellSegmentType::Entities);
        if (seg == nullptr) {
            continue;
        }
        const std::string text(seg->payload.begin(), seg->payload.end());
        const nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
        if (doc.is_discarded() || !doc.is_object() || !doc.contains("entities")) {
            continue;
        }
        for (const nlohmann::json& item : doc["entities"]) {
            if (!item.is_object() || item.value("name", "") != "terrain_entity") {
                continue;
            }
            if (!item.contains("components")) {
                continue;
            }
            for (const nlohmann::json& comp : item["components"]) {
                if (comp.is_object() && comp.value("type", "") == "Terrain") {
                    terrainCompSeen = true;
                    packedAsset = comp.value("asset", "");
                }
            }
        }
    }
    Check(t, !anyTerrainSeg, "包内无 TERRAIN 段", __LINE__);
    Check(t, terrainCompSeen, "ENTITIES 段含 Terrain 组件", __LINE__);
    Check(t, packedAsset.find("terrains/src_asset") != std::string::npos,
          "assetPath 改写指向复制目录", __LINE__);
    {
        TerrainDataAsset probe;
        std::string loadError;
        Check(t, probe.Load(TerrainDataAsset::ResolveDir(packedAsset), &loadError),
              "打包后 assetPath 可解析加载", __LINE__);
    }

    // 组件模式打开打包世界：Terrain 实体随 ENTITIES 流送挂载 → 4 tile 驻留。
    {
        Scene playScene("play");
        WorldHost host;
        Check(t, host.Open(outDir + "/pack_world.world", playScene, nullptr), "打开打包世界",
              __LINE__);
        Entity* mounted = nullptr;
        for (int i = 0; i < 400 && mounted == nullptr; ++i) {
            host.Update(glm::vec3{8.0f, 5.0f, 8.0f}, 1.0f / 60.0f);
            mounted = FindFirstTerrainEntity(playScene);
            if (mounted == nullptr) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        Check(t, mounted != nullptr, "流送挂载后出现 Terrain 实体", __LINE__);
        if (mounted != nullptr) {
            Check(t, mounted->Get<Terrain>()->assetPath.find("terrains/src_asset") !=
                         std::string::npos,
                  "挂载实体 assetPath 为打包后路径", __LINE__);
            TerrainSystem system;
            system.SetStreamingEnabled(false);
            system.Bind(playScene, nullptr);
            Check(t, Settle(system, glm::vec3{8.0f, 5.0f, 8.0f}), "打包世界组件模式收敛",
                  __LINE__);
            Check(t, system.Stats().terrainCount == 1 && system.Stats().residentTiles == 4,
                  "打包世界驻留 4 tile", __LINE__);
            Check(t, ChunkEntities(playScene).size() == 4, "打包世界生成 4 个 chunk", __LINE__);
            float height = -1.0f;
            Check(t, system.SampleHeight(4.0f, 4.0f, height) && std::fabs(height - 2.5f) < 1.0e-4f,
                  "打包世界采样高度 2.5", __LINE__);
            system.Unbind();
            playScene.FlushPendingDestroy();
        }
        host.Close();
    }
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

void TestWorldPackReferencedAsset(TestContext& t) {
    const auto rootOpt = AssetPaths::AssetsRoot();
    Check(t, rootOpt.has_value() && !rootOpt->empty(), "资源根可用", __LINE__);
    if (!rootOpt || rootOpt->empty()) {
        return;
    }
    const std::string assetDir = *rootOpt + "/terrains/r2_pack_ref";
    const std::string outDir = *rootOpt + "/worlds/r2_pack_ref_world";
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(assetDir), ec);
    std::filesystem::remove_all(std::filesystem::path(outDir), ec);

    std::string error;
    Check(t, TerrainDataAsset::Create("terrains/r2_pack_ref", "r2_pack_ref", CellCoord{0, 0},
                                      CellCoord{0, 0}, 1.0f, &error),
          "创建资源根内资产", __LINE__);
    Scene scene("ref_src");
    AddTerrainEntity(scene, "terrains/r2_pack_ref", CellCoord{0, 0}, CellCoord{0, 0},
                     CellCoord{0, 0});
    WorldPackStats stats;
    const bool ok = PackSceneToWorld(scene, "r2_pack_ref_world", outDir, &stats, &error, true);
    Check(t, ok, "引用资产打包成功", __LINE__);
    Check(t, stats.terrainCells == 0 && stats.terrainEntities == 1, "引用口径统计", __LINE__);
    Check(t, stats.terrainAssetsReferenced == 1 && stats.terrainAssetsCopied == 0,
          "资源根内资产引用不复制", __LINE__);
    Check(t, !FileSystem::Exists(outDir + "/terrains"), "引用时不产生 terrains/ 副本", __LINE__);

    // 包内 assetPath 保持资源根相对路径
    WorldIndex index;
    Check(t, WorldIndex::Load(outDir + "/r2_pack_ref_world.world", index, &error), "读引用世界清单",
          __LINE__);
    std::string packedAsset;
    for (const WorldCellEntry& entry : index.cells) {
        const auto bytes = FileSystem::ReadBinary(outDir + "/" + entry.package);
        if (!bytes.has_value()) {
            continue;
        }
        CellPackage pkg;
        if (!CellPackage::Decode(*bytes, pkg)) {
            continue;
        }
        const CellSegment* seg = pkg.Find(CellSegmentType::Entities);
        if (seg == nullptr) {
            continue;
        }
        const std::string text(seg->payload.begin(), seg->payload.end());
        const nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
        if (doc.is_discarded() || !doc.is_object() || !doc.contains("entities")) {
            continue;
        }
        for (const nlohmann::json& item : doc["entities"]) {
            if (!item.is_object() || !item.contains("components")) {
                continue;
            }
            for (const nlohmann::json& comp : item["components"]) {
                if (comp.is_object() && comp.value("type", "") == "Terrain") {
                    packedAsset = comp.value("asset", "");
                }
            }
        }
    }
    Check(t, packedAsset == "terrains/r2_pack_ref", "引用资产 assetPath 保持相对路径", __LINE__);

    std::filesystem::remove_all(std::filesystem::path(outDir), ec);
    std::filesystem::remove_all(std::filesystem::path(assetDir), ec);
}

// ---- R2.3 统一地形准备：旧包迁移注入 / 新包实体不注入 / 纯实体世界无地形 ---------

void TestWorldTerrainPrepare(TestContext& t) {
    const std::filesystem::path root = TempRoot("prepare");
    std::string error;

    // 旧包：仅地形夹具 → TERRAIN 段（16 tile）
    const std::string legacyDir = (root / "legacy").string();
    {
        Scene fixtureScene("fixture");
        Entity& fixtureEntity = fixtureScene.CreateEntity("Terrain");
        MeshRenderer& mesh = fixtureEntity.Add<MeshRenderer>();
        mesh.primitive = MeshRenderer::Primitive::Terrain;
        WorldPackStats stats;
        Check(t, PackSceneToWorld(fixtureScene, "r2_legacy_probe", legacyDir, &stats, &error, true),
              "旧夹具口径打包成功", __LINE__);
        Check(t, stats.terrainCells == 16, "旧夹具写 16 个 TERRAIN 段", __LINE__);
    }
    const auto assetsRoot = AssetPaths::AssetsRoot();
    Check(t, assetsRoot.has_value(), "资源根可用", __LINE__);
    const std::string probeAssetDir =
        assetsRoot ? *assetsRoot + "/terrains/r2_legacy_probe" : std::string{};
    if (assetsRoot) {
        std::error_code ec;
        std::filesystem::remove_all(std::filesystem::path(probeAssetDir), ec);
    }
    WorldTerrainOpenInfo legacyInfo;
    Check(t, PrepareWorldTerrainForOpen(legacyDir + "/r2_legacy_probe.world", "r2_legacy_probe",
                                        &legacyInfo, &error),
          "旧包地形准备成功", __LINE__);
    Check(t, legacyInfo.legacyTerrainSegments && !legacyInfo.hasTerrainEntity, "旧包识别", __LINE__);
    Check(t, legacyInfo.injectTerrainEntity && legacyInfo.hasTerrainAsset, "旧包需注入地形实体",
          __LINE__);
    Check(t, legacyInfo.migratedTiles == 16, "旧包迁移 16 tile", __LINE__);
    Check(t, legacyInfo.assetRel == "terrains/r2_legacy_probe", "旧包资产路径", __LINE__);
    Check(t, legacyInfo.tileMin.x == -2 && legacyInfo.tileMin.y == -2 &&
                 legacyInfo.tileMax.x == 1 && legacyInfo.tileMax.y == 1,
          "旧包 tile 范围 (-2,-2)..(1,1)", __LINE__);
    Check(t, FileSystem::Exists(probeAssetDir + "/terrain.json"), "旧包迁移写出资产", __LINE__);
    {
        WorldTerrainOpenInfo again;
        Check(t, PrepareWorldTerrainForOpen(legacyDir + "/r2_legacy_probe.world",
                                            "r2_legacy_probe", &again, &error),
              "旧包二次准备成功", __LINE__);
        Check(t, again.injectTerrainEntity && again.hasTerrainAsset && again.migratedTiles == 0,
              "已有资产复用不重复抽取", __LINE__);
    }

    // 新格式包（ENTITIES 含 Terrain 组件）→ 不注入
    const std::filesystem::path packRoot = TempRoot("prepare_pack");
    const std::string assetDir = (packRoot / "asset").string();
    Check(t, TerrainDataAsset::Create(assetDir, "asset", CellCoord{0, 0}, CellCoord{0, 0}, 0.0f,
                                      &error),
          "创建新格式测试资产", __LINE__);
    Scene newScene("new");
    AddTerrainEntity(newScene, assetDir, CellCoord{0, 0}, CellCoord{0, 0}, CellCoord{0, 0});
    const std::string newDir = (packRoot / "world").string();
    WorldPackStats newStats;
    Check(t, PackSceneToWorld(newScene, "r2_new_probe", newDir, &newStats, &error, true),
          "新格式打包成功", __LINE__);
    WorldTerrainOpenInfo newInfo;
    Check(t, PrepareWorldTerrainForOpen(newDir + "/r2_new_probe.world", "r2_new_probe", &newInfo,
                                        &error),
          "新格式地形准备成功", __LINE__);
    Check(t, !newInfo.legacyTerrainSegments && newInfo.hasTerrainEntity, "新格式识别 Terrain 实体",
          __LINE__);
    Check(t, !newInfo.injectTerrainEntity && !newInfo.hasTerrainAsset, "新格式不注入地形实体",
          __LINE__);

    // 纯实体世界 → 无地形
    const std::string pureDir = (packRoot / "pure").string();
    Scene pureScene("pure");
    Entity& box = pureScene.CreateEntity("Box");
    box.transform.SetLocalPosition(glm::vec3{1.0f, 0.0f, 1.0f});
    Check(t, PackSceneToWorld(pureScene, "r2_pure_probe", pureDir, &newStats, &error, false),
          "纯实体打包成功", __LINE__);
    WorldTerrainOpenInfo pureInfo;
    Check(t, PrepareWorldTerrainForOpen(pureDir + "/r2_pure_probe.world", "r2_pure_probe",
                                        &pureInfo, &error),
          "纯实体世界地形准备成功", __LINE__);
    Check(t, !pureInfo.legacyTerrainSegments && !pureInfo.hasTerrainEntity &&
                 !pureInfo.injectTerrainEntity && !pureInfo.hasTerrainAsset,
          "纯实体世界无地形", __LINE__);

    if (assetsRoot) {
        std::error_code ec;
        std::filesystem::remove_all(std::filesystem::path(probeAssetDir), ec);
    }
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::remove_all(packRoot, ec);
}

// ---- R2.4 地形平移命令（gridOffset 撤销/重做）与内部实体判定 ----------------------

void TestTerrainMoveCommandAndInternalEntity(TestContext& t) {
    Scene scene("move");
    Entity& entity = AddTerrainEntity(scene, "terrains/whatever", CellCoord{0, 0},
                                      CellCoord{1, 1}, CellCoord{0, 0});
    const EntityId id = entity.id;
    UndoStack undo;
    undo.MarkSaved();
    undo.Execute(std::make_unique<TerrainMoveCommand>(scene, id, CellCoord{0, 0},
                                                      CellCoord{2, -1}, "移动地形"));
    Check(t, undo.IsDirty(), "移动命令入栈后脏", __LINE__);
    Check(t, std::string{undo.UndoName()} == "移动地形", "撤销名", __LINE__);
    Terrain* terrain = scene.Find(id)->Get<Terrain>();
    Check(t, terrain->gridOffset.x == 2 && terrain->gridOffset.y == -1, "命令后 gridOffset (2,-1)",
          __LINE__);
    Check(t, scene.Find(id)->transform.GetLocalPosition().x == 32.0f &&
                 scene.Find(id)->transform.GetLocalPosition().z == -16.0f,
          "命令后位置吸附 16 m 网格", __LINE__);
    Check(t, undo.Undo(), "撤销移动", __LINE__);
    Check(t, terrain->gridOffset.x == 0 && terrain->gridOffset.y == 0 &&
                 scene.Find(id)->transform.GetLocalPosition().x == 0.0f,
          "撤销恢复 gridOffset/位置", __LINE__);
    Check(t, undo.Redo(), "重做移动", __LINE__);
    Check(t, terrain->gridOffset.x == 2 && terrain->gridOffset.y == -1, "重做恢复 (2,-1)", __LINE__);

    Entity& chunk = scene.CreateEntity("chunk", "terrain_chunk");
    Entity& cellRoot = scene.CreateEntity("cell_0_0", "world_cell");
    Entity& legacyTerrain = scene.CreateEntity("terrain_0_0", "world_terrain");
    Check(t, IsWorldInternalEntity(chunk) && IsWorldInternalEntity(cellRoot) &&
                 IsWorldInternalEntity(legacyTerrain),
          "内部实体判定（terrain_chunk/world_cell/world_terrain）", __LINE__);
    Check(t, !IsWorldInternalEntity(entity), "地形组件实体本身不是内部实体", __LINE__);
    Entity& normal = scene.CreateEntity("plain");
    Check(t, !IsWorldInternalEntity(normal), "普通实体不是内部实体", __LINE__);
}

// ---- R2 验收修复：跨 tile 连续法线（边界中心差分 + 缺邻居回落单侧差分）-----------

void TestTerrainEdgeNormals(TestContext& t) {
    TerrainTileData a;
    TerrainTileData b;
    a.cell = CellCoord{0, 0};
    b.cell = CellCoord{1, 0};
    // 连续但带曲率的高度场：共享边界 (gx=16) 两侧高度相等，但单侧差分一侧前向一侧后向，
    // 在带曲率的边界上不相等（就是用户看到的接缝细亮/暗线）。
    const auto heightAtWorld = [](int gx, int row) {
        return 1.5f * std::sin(0.35f * static_cast<float>(gx)) + 0.05f * static_cast<float>(row) +
               0.2f * static_cast<float>(row % 3);
    };
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 0; col < kTerrainTileGrid; ++col) {
            a.heights[static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(col)] =
                heightAtWorld(col, row);
            b.heights[static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(col)] =
                heightAtWorld(col + kTerrainCellQuads, row);
        }
    }
    bool borderEqual = true;
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        borderEqual = borderEqual &&
                      a.heights[static_cast<std::size_t>(row) * kTerrainTileGrid + kTerrainCellQuads] ==
                          b.heights[static_cast<std::size_t>(row) * kTerrainTileGrid];
    }
    Check(t, borderEqual, "共享边界两侧高度逐位一致", __LINE__);

    // 无邻居（历史单侧差分）：边界法线不连续（证明问题真实存在且默认行为未被改动）。
    const MeshData rawA = MakeTerrainTileMeshData(a);
    const MeshData rawB = MakeTerrainTileMeshData(b);
    Check(t, rawA.vertices.size() == kTerrainTileVertices && rawB.vertices.size() == kTerrainTileVertices,
          "LOD0 顶点数 289", __LINE__);
    float rawMaxDiff = 0.0f;
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        const glm::vec3 na = rawA.vertices[static_cast<std::size_t>(row) * kTerrainTileGrid + kTerrainCellQuads].normal;
        const glm::vec3 nb = rawB.vertices[static_cast<std::size_t>(row) * kTerrainTileGrid].normal;
        rawMaxDiff = std::max(rawMaxDiff, glm::length(na - nb));
    }
    Check(t, rawMaxDiff > 1.0e-3f, "缺邻居时单侧差分边界法线不连续（基线）", __LINE__);

    // 显式传全 false 的 edges 必须与不传逐位一致（保持历史调用者输出不变）。
    TerrainEdgeHeights emptyEdges;
    const MeshData sameA = MakeTerrainTileMeshData(a, CellCoord{0, 0}, &emptyEdges);
    Check(t, sameA.vertices.size() == rawA.vertices.size() &&
                 std::memcmp(sameA.vertices.data(), rawA.vertices.data(),
                             rawA.vertices.size() * sizeof(MeshVertex)) == 0,
          "全 false edges 与默认逐位一致", __LINE__);

    // 提供邻居边界内侧采样（stride 1/2/4）：边界顶点法线两侧一致。
    TerrainEdgeHeights ea;
    ea.hasRight = true;
    TerrainEdgeHeights eb;
    eb.hasLeft = true;
    for (int lod = 0; lod < kTerrainEdgeLodLevels; ++lod) {
        const int stride = 1 << lod;
        for (int row = 0; row < kTerrainTileGrid; ++row) {
            ea.right[static_cast<std::size_t>(lod)][static_cast<std::size_t>(row)] =
                b.heights[static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(stride)];
            eb.left[static_cast<std::size_t>(lod)][static_cast<std::size_t>(row)] =
                a.heights[static_cast<std::size_t>(row) * kTerrainTileGrid + kTerrainCellQuads - stride];
        }
    }
    const MeshData meshA = MakeTerrainTileMeshData(a, CellCoord{0, 0}, &ea);
    const MeshData meshB = MakeTerrainTileMeshData(b, CellCoord{0, 0}, &eb);
    float edgeMaxDiff = 0.0f;
    float posMaxDiff = 0.0f;
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        const MeshVertex& va = meshA.vertices[static_cast<std::size_t>(row) * kTerrainTileGrid + kTerrainCellQuads];
        const MeshVertex& vb = meshB.vertices[static_cast<std::size_t>(row) * kTerrainTileGrid];
        edgeMaxDiff = std::max(edgeMaxDiff, glm::length(va.normal - vb.normal));
        posMaxDiff = std::max(posMaxDiff, glm::length(va.position - vb.position));
    }
    Check(t, edgeMaxDiff < 1.0e-5f, "LOD0 接缝两侧法线连续（误差 < 1e-5）", __LINE__);
    Check(t, posMaxDiff < 1.0e-6f, "LOD0 接缝两侧顶点位置一致", __LINE__);

    // 非边界顶点不受 edges 影响（内部仍是中心差分）。
    bool interiorSame = true;
    for (int row = 0; row < kTerrainTileGrid; ++row) {
        for (int col = 1; col < kTerrainCellQuads; ++col) {
            const MeshVertex& r = rawA.vertices[static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(col)];
            const MeshVertex& e = meshA.vertices[static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(col)];
            if (std::memcmp(&r.normal, &e.normal, sizeof(glm::vec3)) != 0) {
                interiorSame = false;
            }
        }
    }
    Check(t, interiorSame, "边缘 edges 不改动内部顶点法线", __LINE__);

    // 粗 LOD（stride 2/4）：同一份 edges 让粗网格接缝法线也连续。
    for (int lod = 1; lod < kTerrainLodLevelCount; ++lod) {
        const int n = TerrainLodGridSize(lod);
        TerrainMeshOptions optsA;
        optsA.lodLevel = lod;
        optsA.includeSkirt = false;
        optsA.edges = ea;
        TerrainMeshOptions optsB;
        optsB.lodLevel = lod;
        optsB.includeSkirt = false;
        optsB.edges = eb;
        const MeshData ma = BuildTerrainMesh(a, optsA, CellCoord{0, 0});
        const MeshData mb = BuildTerrainMesh(b, optsB, CellCoord{0, 0});
        Check(t, ma.vertices.size() == static_cast<std::size_t>(n * n) &&
                     mb.vertices.size() == static_cast<std::size_t>(n * n),
              "粗 LOD 基础顶点数 n*n", __LINE__);
        float coarseDiff = 0.0f;
        for (int row = 0; row < n; ++row) {
            const glm::vec3 na = ma.vertices[static_cast<std::size_t>(row) * n + (n - 1)].normal;
            const glm::vec3 nb = mb.vertices[static_cast<std::size_t>(row) * n].normal;
            coarseDiff = std::max(coarseDiff, glm::length(na - nb));
        }
        Check(t, coarseDiff < 1.0e-5f, "粗 LOD 接缝两侧法线连续", __LINE__);
    }
}

// ---- R2 验收修复：删除地形立即清理 chunk；其它地形不受影响 -------------------------

void TestTerrainDeleteCleanup(TestContext& t) {
    const std::filesystem::path root = TempRoot("delete");
    std::string error;
    const std::string dirA = (root / "assetA").string();
    const std::string dirB = (root / "assetB").string();
    Check(t, TerrainDataAsset::Create(dirA, "assetA", CellCoord{0, 0}, CellCoord{1, 0}, 1.0f, &error),
          "创建 A 资产 2x1", __LINE__);
    Check(t, TerrainDataAsset::Create(dirB, "assetB", CellCoord{0, 0}, CellCoord{0, 0}, 4.0f, &error),
          "创建 B 资产 1x1", __LINE__);

    Scene scene("delete");
    Entity& entityA = AddTerrainEntity(scene, dirA, CellCoord{0, 0}, CellCoord{1, 0}, CellCoord{0, 0});
    Entity& entityB = AddTerrainEntity(scene, dirB, CellCoord{0, 0}, CellCoord{0, 0}, CellCoord{3, 0});
    const EntityId idA = entityA.id;
    const EntityId idB = entityB.id;

    TerrainSystem system;
    system.SetStreamingEnabled(false);
    system.Bind(scene, nullptr);
    Check(t, Settle(system, glm::vec3{40.0f, 5.0f, 8.0f}), "双地形收敛", __LINE__);
    Check(t, ChunkEntities(scene).size() == 3, "共 3 个 chunk", __LINE__);
    Check(t, system.Stats().terrainCount == 2 && system.Stats().residentTiles == 3,
          "2 地形 / 3 tile 驻留", __LINE__);
    Check(t, !system.ChunkEntityOf(CellCoord{3, 0}).IsNull(), "B chunk 位于世界格 (3,0)", __LINE__);
    const u64 uidB = system.TerrainEntityUid(idB);
    Check(t, uidB != 0, "地形实体 uid 非 0", __LINE__);
    Check(t, system.TerrainEntityByUid(uidB) == idB, "uid 反查地形实体", __LINE__);

    // 与 EditorActions::DeleteEntity 同路径：RemoveTerrain → DestroyEntity → Flush。
    system.RemoveTerrain(idB);
    scene.DestroyEntity(idB);
    scene.FlushPendingDestroy();
    Check(t, scene.Find(idB) == nullptr, "B 实体已销毁", __LINE__);
    const std::vector<Entity*> chunksAfterDelete = ChunkEntities(scene);
    Check(t, chunksAfterDelete.size() == 2, "删除 B 后只剩 A 的 2 个 chunk", __LINE__);
    bool onlyAChunks = true;
    for (Entity* chunk : chunksAfterDelete) {
        const glm::vec3 local = chunk->transform.GetLocalPosition();
        if (std::fabs(local.x) > 48.0f) { // B 的 chunk local = -48；A = 0
            onlyAChunks = false;
        }
    }
    Check(t, onlyAChunks, "残留 chunk 全部属于 A", __LINE__);
    Check(t, system.ChunkEntityOf(CellCoord{3, 0}).IsNull(), "B 世界格 chunk 查询为空", __LINE__);
    Check(t, system.TerrainEntityByUid(uidB).IsNull(), "B 删除后 uid 反查为空", __LINE__);
    Check(t, system.TerrainFor(idB) == nullptr, "B 删除后 TerrainFor 为空", __LINE__);

    // 继续驱动若干帧：不得复活 B 的 chunk，A 照常可采样。
    for (int i = 0; i < 5; ++i) {
        system.Update(1.0f / 60.0f, glm::vec3{40.0f, 5.0f, 8.0f});
    }
    Check(t, ChunkEntities(scene).size() == 2, "删除后多帧驱动不复活 chunk", __LINE__);
    Check(t, system.Stats().terrainCount == 1 && system.Stats().residentTiles == 2,
          "删除后统计 1 地形 / 2 tile", __LINE__);
    float h = -1.0f;
    Check(t, system.SampleHeight(4.0f, 4.0f, h) && std::fabs(h - 1.0f) < 1.0e-4f, "A 仍可采样",
          __LINE__);
    Check(t, system.SampleHeight(49.0f, 4.0f, h) == false, "B 原位置不再命中", __LINE__);

    system.Unbind();
    scene.FlushPendingDestroy();
    Check(t, ChunkEntities(scene).empty(), "Unbind 后 chunk 全清", __LINE__);
    Check(t, scene.Find(idA) != nullptr, "A 实体保留", __LINE__);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// ---- R2 验收修复：多地形笔刷按命中实体定位（含 gridOffset）与撤销不重建场景 ---------

void TestTerrainMultiBrushAndUndo(TestContext& t) {
    const std::filesystem::path root = TempRoot("brush");
    std::string error;
    const std::string dirA = (root / "assetA").string();
    const std::string dirB = (root / "assetB").string();
    Check(t, TerrainDataAsset::Create(dirA, "assetA", CellCoord{0, 0}, CellCoord{1, 0}, 1.0f, &error),
          "创建 A 资产 2x1", __LINE__);
    Check(t, TerrainDataAsset::Create(dirB, "assetB", CellCoord{0, 0}, CellCoord{0, 0}, 2.0f, &error),
          "创建 B 资产 1x1", __LINE__);

    Scene scene("brush");
    Entity& entityA = AddTerrainEntity(scene, dirA, CellCoord{0, 0}, CellCoord{1, 0}, CellCoord{0, 0});
    Entity& entityB = AddTerrainEntity(scene, dirB, CellCoord{0, 0}, CellCoord{0, 0}, CellCoord{2, 0});
    const EntityId idA = entityA.id;
    const EntityId idB = entityB.id;

    TerrainSystem system;
    system.SetStreamingEnabled(false);
    system.Bind(scene, nullptr);
    const glm::vec3 camera{36.0f, 8.0f, 8.0f};
    Check(t, Settle(system, camera), "双地形收敛", __LINE__);

    TerrainDataAsset* assetA0 = system.AssetOf(idA);
    TerrainDataAsset* assetB0 = system.AssetOf(idB);
    Check(t, assetA0 != nullptr && assetB0 != nullptr, "两个资产均可取", __LINE__);
    if (assetA0 == nullptr || assetB0 == nullptr) {
        system.Unbind();
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        return;
    }
    const TerrainTileData beforeA = *assetA0->Tile(CellCoord{1, 0});
    const TerrainTileData beforeB = *assetB0->Tile(CellCoord{0, 0});

    // 活动地形设为 A（与历史一致：笔刷以前只看活动地形 → 打 B 无效/打到 A）。
    system.SetActiveTerrain(idA);
    Check(t, system.ActiveTerrainEntity() == idA, "活动地形为 A", __LINE__);

    UndoStack undo;
    undo.MarkSaved();
    TerrainEdit edit;
    edit.SetEnabled(true);
    TerrainEditConfig cfg;
    cfg.brush = BrushType::Raise;
    cfg.radius = 2.0f;
    cfg.strength = 20.0f;
    edit.SetConfig(cfg);

    // B 世界格 (2,0)：世界 x∈[32,48)；目标是资产格 (0,0)，顶点世界 (33,4) = 资产 col1,row4。
    TerrainRayHit hit;
    hit.hit = true;
    hit.point = glm::vec3{35.0f, 2.0f, 8.0f};
    hit.cell = CellCoord{0, 0};
    hit.worldCell = CellCoord{2, 0};
    hit.terrainEntity = idB;
    Check(t, edit.BeginStroke(&system, hit), "对 B 开始笔刷", __LINE__);
    Check(t, edit.ApplyStroke(&system, hit, 0.1f), "对 B 应用笔刷", __LINE__);
    const TerrainTileData* midB = system.TileFor(idB, CellCoord{0, 0});
    Check(t, midB != nullptr, "B tile 可读", __LINE__);
    if (midB != nullptr) {
        // 世界 (35,8) = 资产格 (0,0) 的 col3,row8（offset (2,0) 使世界 x-32）。
        const float raisedAtVertex =
            midB->heights[8u * kTerrainTileGrid + 3u] - beforeB.heights[8u * kTerrainTileGrid + 3u];
        Check(t, raisedAtVertex > 0.05f, "B 的资产格 (0,0) 顶点按世界坐标 (35,8) 抬升（gridOffset 生效）",
              __LINE__);
    }
    Check(t, *assetA0->Tile(CellCoord{1, 0}) == beforeA, "A 不受影响", __LINE__);
    Check(t, edit.EndStroke(&system, &undo), "结束笔刷提交", __LINE__);
    Check(t, undo.UndoDepth() == 1 && !undo.UndoNeedsSceneRebuild(),
          "笔刷入栈且不需要整场重建", __LINE__);
    const TerrainTileData afterB = *assetB0->Tile(CellCoord{0, 0});
    Check(t, !(afterB == beforeB), "B 数据已变化", __LINE__);

    // 结构重载（整场文本 LoadFromString：实体 id 全部重排、uid 保留）后撤销：
    // 撤销命令须按 uid 找回 B 并懒读/懒绑定资产，且不得触发 OnSceneRebuilt 重建（卡顿根因）。
    const std::string snapshot = SceneSerializer::SaveToString(scene, true);
    Check(t, !snapshot.empty(), "场景快照非空", __LINE__);
    Check(t, SceneSerializer::LoadFromString(scene, snapshot, &error), "结构重载场景", __LINE__);
    scene.RefreshTransforms();
    system.OnSceneRebuilt();
    Check(t, ChunkEntities(scene).empty(), "重载后 chunk 清空", __LINE__);
    EntityId resolvedA{};
    EntityId resolvedB{};
    scene.ForEachEntity([&](Entity& e) {
        if (const Terrain* c = e.Get<Terrain>(); c != nullptr) {
            if (c->assetPath == ForwardSlashes(dirA)) {
                resolvedA = e.id;
            } else if (c->assetPath == ForwardSlashes(dirB)) {
                resolvedB = e.id;
            }
        }
    });
    Check(t, !resolvedA.IsNull() && !resolvedB.IsNull(), "重载后按资产路径找回 A/B 实体", __LINE__);
    Check(t, resolvedB != idB, "重载后实体句柄已重排", __LINE__);
    Check(t, system.TerrainCount() == 0, "OnSceneRebuilt 清空运行态绑定", __LINE__);

    // 关键：撤销不得触发整场重建（NeedsSceneRebuild=false），且按 uid 找回重载后的 B 实体写入。
    Check(t, !undo.UndoNeedsSceneRebuild(), "笔刷撤销不要求整场重建", __LINE__);
    Check(t, undo.Undo(), "重载后撤销（按 uid 解析 B + 懒绑定资产）", __LINE__);
    TerrainDataAsset* restoredB = resolvedB.IsNull() ? nullptr : system.AssetOf(resolvedB);
    Check(t, restoredB != nullptr, "撤销后懒绑定解析到 B 资产", __LINE__);
    if (restoredB != nullptr) {
        const TerrainTileData* tileB = restoredB->Tile(CellCoord{0, 0});
        Check(t, tileB != nullptr && *tileB == beforeB, "撤销恢复 B 原始高度（逐位一致）", __LINE__);
    }
    if (TerrainDataAsset* stillA = resolvedA.IsNull() ? nullptr : system.AssetOf(resolvedA);
        stillA != nullptr) {
        const TerrainTileData* tileA = stillA->Tile(CellCoord{1, 0});
        Check(t, tileA != nullptr && *tileA == beforeA, "重载+撤销后 A 数据未变", __LINE__);
    }
    Check(t, undo.Redo(), "重做恢复 B 笔刷结果", __LINE__);
    if (restoredB != nullptr) {
        const TerrainTileData* tileB = restoredB->Tile(CellCoord{0, 0});
        Check(t, tileB != nullptr && *tileB == afterB, "重做后 B 等于笔刷结果", __LINE__);
    }

    Check(t, Settle(system, camera), "重载/撤销后重新收敛", __LINE__);
    Check(t, ChunkEntities(scene).size() == 3, "重新生成 3 个 chunk", __LINE__);
    Check(t, system.Stats().terrainCount == 2, "两个地形重新绑定", __LINE__);

    // 多地形笔刷（Update 射线路径）：活动地形仍为 A，射线命中 B → 目标为 B。
    system.SetActiveTerrain(resolvedA);
    UndoStack undo2;
    undo2.MarkSaved();
    TerrainEdit edit2;
    edit2.SetEnabled(true);
    edit2.SetConfig(cfg);
    TerrainEditInput in;
    in.dt = 0.05f;
    in.worldMode = true;
    in.editable = true;
    in.view3D = true;
    in.pointerInView = true;
    in.hasRay = true;
    in.rayOrigin = glm::vec3{35.0f, 10.0f, 8.0f};
    in.rayDir = glm::vec3{0.0f, -1.0f, 0.0f};
    in.primaryPressed = true;
    in.primaryDown = false;
    edit2.Update(&system, &undo2, in);
    Check(t, edit2.HoverHit().hit, "Update 射线命中", __LINE__);
    Check(t, edit2.HoverHit().terrainEntity == resolvedB, "hover 指向命中的 B（非活动地形 A）",
          __LINE__);
    Check(t, edit2.HoverHit().cell == CellCoord{0, 0} && edit2.HoverHit().worldCell == CellCoord{2, 0},
          "hover 资产格/世界格正确", __LINE__);
    Check(t, undo2.UndoDepth() == 1, "多地形 Update 一笔进入撤销栈", __LINE__);
    Check(t, !edit2.IsStroking(), "单次点击已提交", __LINE__);
    const TerrainTileData afterB2 = restoredB != nullptr && restoredB->Tile(CellCoord{0, 0}) != nullptr
                                        ? *restoredB->Tile(CellCoord{0, 0})
                                        : TerrainTileData{};
    Check(t, !(afterB2 == afterB), "B 第二次笔刷再次变化", __LINE__);
    if (TerrainDataAsset* stillA = resolvedA.IsNull() ? nullptr : system.AssetOf(resolvedA);
        stillA != nullptr) {
        const TerrainTileData* tileA = stillA->Tile(CellCoord{1, 0});
        Check(t, tileA != nullptr && *tileA == beforeA, "多地形笔刷不误改 A", __LINE__);
    }
    Check(t, undo2.Undo(), "撤销第二笔", __LINE__);
    if (restoredB != nullptr) {
        const TerrainTileData* tileB = restoredB->Tile(CellCoord{0, 0});
        Check(t, tileB != nullptr && *tileB == afterB, "撤销第二笔恢复首笔结果", __LINE__);
    }

    system.Unbind();
    scene.FlushPendingDestroy();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// ---- R2 验收修复：场景视图相机设置（钳制/持久化）与撤销重建标记 --------------------

void TestSceneCameraAndRebuildFlags(TestContext& t) {
    SceneViewPanel panel;
    const SceneCameraSettings defaults = panel.GetSceneCameraSettings();
    Check(t, std::fabs(defaults.fovDegrees - 60.0f) < 1.0e-6f &&
                 std::fabs(defaults.nearPlane - 0.1f) < 1.0e-6f &&
                 std::fabs(defaults.farPlane - 100.0f) < 1.0e-6f &&
                 std::fabs(defaults.orbitMaxDistance - 200.0f) < 1.0e-6f,
          "SceneViewPanel 相机默认值 60/0.1/100/200", __LINE__);

    SceneCameraSettings wild;
    wild.fovDegrees = 500.0f;
    wild.nearPlane = -3.0f;
    wild.farPlane = 10.0f;
    wild.orbitMaxDistance = 5.0f;
    panel.SetSceneCameraSettings(wild);
    SceneCameraSettings clamped = panel.GetSceneCameraSettings();
    Check(t, std::fabs(clamped.fovDegrees - 120.0f) < 1.0e-6f, "FOV 上限钳 120", __LINE__);
    Check(t, std::fabs(clamped.nearPlane - 0.01f) < 1.0e-6f, "近裁剪下限钳 0.01", __LINE__);
    Check(t, std::fabs(clamped.farPlane - 50.0f) < 1.0e-6f, "远裁剪下限钳 50", __LINE__);
    Check(t, std::fabs(clamped.orbitMaxDistance - 10.0f) < 1.0e-6f, "轨道最远下限钳 10", __LINE__);

    const float nan = std::numeric_limits<float>::quiet_NaN();
    SceneCameraSettings bad{nan, nan, nan, nan};
    panel.SetSceneCameraSettings(bad);
    const SceneCameraSettings fallback = panel.GetSceneCameraSettings();
    Check(t, std::fabs(fallback.fovDegrees - 60.0f) < 1.0e-6f &&
                 std::fabs(fallback.nearPlane - 0.1f) < 1.0e-6f &&
                 std::fabs(fallback.farPlane - 100.0f) < 1.0e-6f &&
                 std::fabs(fallback.orbitMaxDistance - 200.0f) < 1.0e-6f,
          "NaN 输入回落默认值", __LINE__);
    SceneCameraSettings huge{20.0f, 5.0f, 5000.0f, 2000.0f};
    panel.SetSceneCameraSettings(huge);
    const SceneCameraSettings big = panel.GetSceneCameraSettings();
    Check(t, std::fabs(big.farPlane - 5000.0f) < 1.0e-3f && std::fabs(big.orbitMaxDistance - 2000.0f) < 1.0e-3f,
          "远裁剪/轨道最远上限接受 5000/2000", __LINE__);

    const std::filesystem::path root = TempRoot("settings");
    const std::string path = (root / "editor.settings.json").string();
    EditorSettings settings;
    settings.sceneCameraFov = 75.0f;
    settings.sceneCameraNear = 0.5f;
    settings.sceneCameraFar = 1200.0f;
    settings.sceneCameraOrbitMaxDistance = 900.0f;
    Check(t, settings.Save(path), "EditorSettings Save", __LINE__);
    const EditorSettings loaded = EditorSettings::Load(path);
    Check(t, std::fabs(loaded.sceneCameraFov - 75.0f) < 1.0e-4f &&
                 std::fabs(loaded.sceneCameraNear - 0.5f) < 1.0e-4f &&
                 std::fabs(loaded.sceneCameraFar - 1200.0f) < 1.0e-4f &&
                 std::fabs(loaded.sceneCameraOrbitMaxDistance - 900.0f) < 1.0e-4f,
          "sceneCamera 段保存/加载往返一致", __LINE__);
    (void)FileSystem::WriteText(path,
                                "{\"sceneCamera\":{\"fov\":999,\"near\":-5,\"far\":1,"
                                "\"orbitMaxDistance\":0}}");
    const EditorSettings clampedLoad = EditorSettings::Load(path);
    Check(t, std::fabs(clampedLoad.sceneCameraFov - 120.0f) < 1.0e-4f &&
                 std::fabs(clampedLoad.sceneCameraNear - 0.01f) < 1.0e-4f &&
                 std::fabs(clampedLoad.sceneCameraFar - 50.0f) < 1.0e-4f &&
                 std::fabs(clampedLoad.sceneCameraOrbitMaxDistance - 10.0f) < 1.0e-4f,
          "EditorSettings Load 对越界相机值钳制", __LINE__);

    // UndoStack::UndoNeedsSceneRebuild / RedoNeedsSceneRebuild：只有结构命令为 true。
    Scene scene("flags");
    scene.CreateEntity("a");
    const std::string before = SceneSerializer::SaveToString(scene);
    scene.CreateEntity("b");
    const std::string after = SceneSerializer::SaveToString(scene, true);
    UndoStack undo;
    undo.Push(std::make_unique<SceneStructureCommand>(scene, nullptr, "创建实体", before, after));
    Check(t, undo.UndoNeedsSceneRebuild(), "结构命令 Undo 需要重建", __LINE__);
    Check(t, !undo.RedoNeedsSceneRebuild(), "空重做栈不需要重建", __LINE__);
    Check(t, undo.Undo(), "结构命令撤销", __LINE__);
    Check(t, undo.RedoNeedsSceneRebuild(), "结构命令 Redo 需要重建", __LINE__);
    Check(t, undo.Redo(), "结构命令重做", __LINE__);
    Check(t, undo.UndoNeedsSceneRebuild(), "重做后撤销仍需要重建", __LINE__);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// ---- R2 验收修复：空闲帧快速路径/材质缓存（多地形时不再每帧全量重建材质与网格）--------

void TestTerrainIdleFastPath(TestContext& t) {
    const std::filesystem::path root = TempRoot("idle");
    std::string error;
    const std::string dir = (root / "asset").string();
    Check(t, TerrainDataAsset::Create(dir, "asset", CellCoord{0, 0}, CellCoord{7, 7}, 0.5f, &error),
          "创建 8x8 资产", __LINE__);

    Scene scene("idle");
    AddTerrainEntity(scene, dir, CellCoord{0, 0}, CellCoord{7, 7}, CellCoord{0, 0});
    AddTerrainEntity(scene, dir, CellCoord{0, 0}, CellCoord{3, 3}, CellCoord{9, 0});
    TerrainSystem system;
    system.SetStreamingEnabled(false);
    system.Bind(scene, nullptr);
    const glm::vec3 camera{40.0f, 8.0f, 40.0f};
    Check(t, Settle(system, camera), "8x8 x2 收敛", __LINE__);
    // 同一资产被两个组件共享（assets 按 dir 缓存），驻留 = 64 + 16。
    Check(t, system.Stats().residentTiles >= 64, "驻留至少 64 tile", __LINE__);
    const auto before = system.Stats();
    const std::size_t chunkCount = ChunkEntities(scene).size();
    const EntityId probeChunk = system.ChunkEntityOf(CellCoord{0, 0});
    Check(t, !probeChunk.IsNull(), "探针 chunk 在位", __LINE__);

    for (int i = 0; i < 120; ++i) {
        system.Update(1.0f / 60.0f, camera);
    }
    const auto after = system.Stats();
    Check(t, after.submittedRebuilds == before.submittedRebuilds, "空闲帧不提交网格重建", __LINE__);
    Check(t, after.completedRebuilds == before.completedRebuilds, "空闲帧不替换网格", __LINE__);
    Check(t, after.residentTiles == before.residentTiles, "空闲帧驻留不变", __LINE__);
    Check(t, system.ChunkEntityOf(CellCoord{0, 0}) == probeChunk, "空闲帧不重建 chunk 实体", __LINE__);
    Check(t, ChunkEntities(scene).size() == chunkCount, "空闲帧 chunk 数不变", __LINE__);
    Check(t, system.IsSettled(), "空闲帧保持收敛", __LINE__);

    // 相机跨锚点 cell 后仍能正常驱动（快速路径不会卡死更新）。
    const CellCoord oldAnchor = system.Stats().anchorCell;
    system.Update(1.0f / 60.0f, camera + glm::vec3{64.0f, 0.0f, 0.0f});
    Check(t, system.Stats().anchorCell != oldAnchor, "锚点变化后正常刷新统计", __LINE__);

    system.Unbind();
    scene.FlushPendingDestroy();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// ---- R2 验收修复：检视面板中途修改地形范围（tileMin/tileMax）即时生效 ----------------

void TestTerrainComponentRangeResize(TestContext& t) {
    const std::filesystem::path root = TempRoot("resize");
    std::string error;
    const std::string dirA = (root / "assetA").string();
    Check(t,
          TerrainDataAsset::Create(dirA, "assetA", CellCoord{0, 0}, CellCoord{1, 1}, 1.0f, &error),
          "创建资产 2x2", __LINE__);

    Scene scene("resize");
    Entity& entityA = AddTerrainEntity(scene, dirA, CellCoord{0, 0}, CellCoord{0, 0}, CellCoord{0, 0});
    const EntityId idA = entityA.id;

    TerrainSystem system;
    system.SetStreamingEnabled(false);
    system.Bind(scene, nullptr);
    const glm::vec3 camera{8.0f, 5.0f, 8.0f};
    Check(t, Settle(system, camera), "初始收敛", __LINE__);
    Check(t, ChunkEntities(scene).size() == 1, "初始 1 个 chunk", __LINE__);
    float h = -1.0f;
    Check(t, system.SampleHeight(4.0f, 4.0f, h) && std::fabs(h - 1.0f) < 1.0e-4f, "初始可采样",
          __LINE__);

    // 扩大范围：(0,0)→(1,1)。资产已含 2x2，无需扩容，但新 tile 应驻留并渲染。
    Entity* entity = scene.Find(idA);
    Check(t, entity != nullptr, "地形实体在位", __LINE__);
    Terrain* component = entity != nullptr ? entity->Get<Terrain>() : nullptr;
    Check(t, component != nullptr, "Terrain 组件在位", __LINE__);
    if (component != nullptr) {
        component->tileMax = CellCoord{1, 1};
        Check(t, Settle(system, camera), "扩大后收敛", __LINE__);
        Check(t, ChunkEntities(scene).size() == 4, "扩大后 4 个 chunk", __LINE__);
        Check(t, system.SampleHeight(20.0f, 20.0f, h) && std::fabs(h - 1.0f) < 1.0e-4f,
              "新增范围可采样", __LINE__);
    }

    // 缩小范围：回 (0,0)。范围外 tile/chunk 立即移除；资产数据与 meta 保留。
    if (component != nullptr) {
        component->tileMax = CellCoord{0, 0};
        Check(t, Settle(system, camera), "缩小后收敛", __LINE__);
        Check(t, ChunkEntities(scene).size() == 1, "缩小后 1 个 chunk", __LINE__);
        Check(t, system.SampleHeight(20.0f, 20.0f, h) == false, "范围外不再命中", __LINE__);
        TerrainDataAsset* asset = system.AssetOf(idA);
        Check(t, asset != nullptr && asset->Meta().tileMax == CellCoord{1, 1}, "资产范围保留",
              __LINE__);
        Check(t, asset != nullptr && asset->Tile(CellCoord{1, 1}) != nullptr, "资产数据保留",
              __LINE__);
    }

    // 再扩大（跨出资产范围）：EnsureRange 扩容，新 tile 填平 0 并标脏（保存场景时写盘）。
    if (component != nullptr) {
        component->tileMax = CellCoord{2, 1};
        Check(t, Settle(system, camera), "扩容后收敛", __LINE__);
        Check(t, ChunkEntities(scene).size() == 6, "扩容后 6 个 chunk", __LINE__);
        TerrainDataAsset* asset = system.AssetOf(idA);
        Check(t, asset != nullptr && asset->Meta().tileMax == CellCoord{2, 1}, "资产 meta 已扩容",
              __LINE__);
        Check(t, system.SampleHeight(40.0f, 8.0f, h) && std::fabs(h) < 1.0e-4f,
              "扩容新 tile 填平 0", __LINE__);
        Check(t, system.SampleHeight(40.0f, 20.0f, h) && std::fabs(h) < 1.0e-4f,
              "扩容新 tile2 填平 0", __LINE__);
        Check(t, asset != nullptr && asset->IsTileDirty(CellCoord{2, 0}) &&
                        asset->IsTileDirty(CellCoord{2, 1}),
              "新 tile 标脏待存", __LINE__);
    }

    // 多帧驱动：已清掉的 chunk 不复活，统计稳定。
    for (int i = 0; i < 5; ++i) {
        system.Update(1.0f / 60.0f, camera);
    }
    Check(t, ChunkEntities(scene).size() == 6, "多帧驱动 chunk 数稳定", __LINE__);

    system.Unbind();
    scene.FlushPendingDestroy();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

} // namespace

int RunTerrainR2SelfTest() {
    std::printf("[TerrainR2SelfTest] 以下 ERROR/WARN 为故意注入坏资产数据的预期日志：\n");
    TestContext t;
    TestTerrainComponentJson(t);
    TestTerrainDataAsset(t);
    TestComponentSystemFullResident(t);
    TestComponentSystemOffsetAndStreaming(t);
    TestWorldPackComponentTerrain(t);
    TestWorldPackReferencedAsset(t);
    TestWorldTerrainPrepare(t);
    TestTerrainMoveCommandAndInternalEntity(t);
    TestTerrainEdgeNormals(t);
    TestTerrainDeleteCleanup(t);
    TestTerrainMultiBrushAndUndo(t);
    TestSceneCameraAndRebuildFlags(t);
    TestTerrainIdleFastPath(t);
    TestTerrainComponentRangeResize(t);
    std::printf("[TerrainR2SelfTest] Terrain/Asset/System checks=%d failures=%d\n", t.checks,
                t.failures);
    std::printf("[TerrainR2SelfTest] %s\n", t.failures == 0 ? "PASS" : "FAIL");
    return t.failures;
}

} // namespace gs::editor
