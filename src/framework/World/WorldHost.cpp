#include "framework/World/WorldHost.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "foundation/ModelCache.h"
#include "foundation/PrimitiveMeshCache.h"
#include "foundation/ResourceManager.h"
#include "foundation/World/CellIO.h"
#include "foundation/World/CellPackage.h"
#include "foundation/Terrain/TerrainCodec.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/ResourceBinder.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "platform/FileSystem.h"
#include "render/Mesh.h"

namespace gs {
namespace {

using Json = nlohmann::json;

struct EntityIdHash {
    std::size_t operator()(const EntityId& id) const noexcept {
        return (static_cast<std::size_t>(id.index) << 32) ^
               static_cast<std::size_t>(id.generation);
    }
};

std::string ParentDirectory(const std::string& path) {
    const std::size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return {};
    }
    return path.substr(0, pos);
}

std::string JoinWorldPath(const std::string& dir, const std::string& relative) {
    if (relative.empty()) {
        return {};
    }
    if (dir.empty()) {
        return relative;
    }
    const char last = dir.back();
    if (last == '/' || last == '\\') {
        return dir + relative;
    }
    return dir + "/" + relative;
}

std::string CellRootName(const CellCoord& coord) {
    return "cell_" + std::to_string(coord.x) + "_" + std::to_string(coord.y);
}

std::string TerrainEntityName(const CellCoord& coord) {
    return "terrain_" + std::to_string(coord.x) + "_" + std::to_string(coord.y);
}

// M17.4：把地形 tile 的材质（4 层路径/uvScale/数量 + tint/受光）同步到 MeshRenderer。
// reloadNull=false 用于逐帧笔刷预览：路径未变且指针为空（加载失败）时不重复尝试，避免刷日志。
void ApplyTerrainRendererMaterial(MeshRenderer& renderer, const TerrainTileData& tile,
                                  ResourceManager* resources, const CellCoord& coord,
                                  bool reloadNull) {
    const auto pathAt = [&tile](int index) -> std::string {
        return index < static_cast<int>(tile.layerCount) &&
                       index >= 0 && index < static_cast<int>(tile.layers.size())
                   ? tile.layers[static_cast<std::size_t>(index)].texturePath
                   : std::string{};
    };
    const auto scaleAt = [&tile](int index) -> float {
        return index < static_cast<int>(tile.layerCount) &&
                       index >= 0 && index < static_cast<int>(tile.layers.size())
                   ? tile.layers[static_cast<std::size_t>(index)].uvScale
                   : 1.0f;
    };
    renderer.primitive = MeshRenderer::Primitive::Terrain;
    renderer.color = tile.tint;
    renderer.receiveLight = tile.receiveLight;
    renderer.layered = tile.layerCount > 0;
    renderer.layerUvScale =
        glm::vec4{scaleAt(0), scaleAt(1), scaleAt(2), scaleAt(3)};

    const auto loadTexture = [resources, &coord](const std::string& path, int layerIndex) {
        if (path.empty() || resources == nullptr) {
            return static_cast<const ITexture*>(nullptr);
        }
        const ITexture* texture = resources->LoadTexture(path);
        if (texture == nullptr) {
            GS_LOG_WARN("世界: cell ({},{}) 地形层 {} 贴图 '{}' 加载失败，按纯色/白色回退",
                        coord.x, coord.y, layerIndex, path);
        }
        return texture;
    };

    const std::string layer0Path = pathAt(0);
    if (renderer.texturePath != layer0Path) {
        renderer.texturePath = layer0Path;
        renderer.texture = loadTexture(layer0Path, 0);
    } else if (reloadNull && renderer.texture == nullptr && !layer0Path.empty()) {
        renderer.texture = loadTexture(layer0Path, 0);
    }
    for (int i = 0; i < 3; ++i) {
        const std::size_t idx = static_cast<std::size_t>(i);
        const std::string path = pathAt(i + 1);
        if (renderer.layerTexturePaths[idx] != path) {
            renderer.layerTexturePaths[idx] = path;
            renderer.layerTextures[idx] = loadTexture(path, i + 1);
        } else if (reloadNull && renderer.layerTextures[idx] == nullptr && !path.empty()) {
            renderer.layerTextures[idx] = loadTexture(path, i + 1);
        }
    }
}

// 预扣 GPU 资源口径（M16.2）：实体带 SpriteRenderer / MeshRenderer 各计 1。
int EntityGpuCost(const Json& item) {
    const auto componentsIt = item.find("components");
    if (componentsIt == item.end() || !componentsIt->is_array()) {
        return 0;
    }
    for (const Json& component : *componentsIt) {
        if (!component.is_object()) {
            continue;
        }
        const auto typeIt = component.find("type");
        if (typeIt == component.end() || !typeIt->is_string()) {
            continue;
        }
        const std::string& type = typeIt->get_ref<const std::string&>();
        if (type == "SpriteRenderer" || type == "MeshRenderer") {
            return 1;
        }
    }
    return 0;
}

bool ReadPositiveInt(const Json& value, u64& out) {
    if (!value.is_number_integer()) {
        return false;
    }
    const i64 raw = value.get<i64>();
    if (raw <= 0) {
        return false;
    }
    out = static_cast<u64>(raw);
    return true;
}


// ---- M16.4 内部实体 / 归属 / 快照辅助 ----------------------------------------

bool IsInternalWorldEntity(const Entity& entity) noexcept {
    return entity.tag == "world_cell" || entity.tag == "world_terrain";
}

// 解析 "cell_<x>_<y>" / "terrain_<x>_<y>" 名字（prefix 含下划线，如 "cell_"）。
bool ParseCellName(const std::string& name, const char* prefix, CellCoord& out) {
    const std::size_t prefixLen = std::strlen(prefix);
    if (name.size() <= prefixLen || name.compare(0, prefixLen, prefix) != 0) {
        return false;
    }
    const char* p = name.c_str() + prefixLen;
    char* end = nullptr;
    const long x = std::strtol(p, &end, 10);
    if (end == p || *end != '_') {
        return false;
    }
    const char* p2 = end + 1;
    const long y = std::strtol(p2, &end, 10);
    if (end == p2 || *end != '\0') {
        return false;
    }
    out = CellCoord{static_cast<int>(x), static_cast<int>(y)};
    return true;
}

using TransformOwnerMap = std::unordered_map<const Transform*, Entity*>;

TransformOwnerMap BuildTransformOwners(Scene& scene) {
    TransformOwnerMap owners;
    owners.reserve(scene.EntityCount() * 2 + 1);
    scene.ForEachEntity([&owners](Entity& entity) { owners.emplace(&entity.transform, &entity); });
    return owners;
}

// 实体归属 cell（与打包口径一致：父子子树整体归位）：
//   - 沿父链找「子树根」= 最近的普通祖先（跳过 cell 根/地形等世界内部实体）；
//   - 用子树根的世界中心（XZ）定 cell，子实体跟随根所在 cell；
//   - 无父（或父是 cell 根）的实体自身即子树根。
CellCoord DetermineEntityCell(const Entity& entity, const TransformOwnerMap& owners) {
    const Entity* root = &entity;
    while (const Transform* parent = root->transform.GetParent()) {
        const auto it = owners.find(parent);
        if (it == owners.end() || it->second == nullptr) {
            break;
        }
        const Entity* parentEntity = it->second;
        if (parentEntity->tag == "world_cell" || parentEntity->tag == "world_terrain") {
            break;
        }
        root = parentEntity;
    }
    // WorldPosition3D 会触发惰性世界矩阵刷新，因此需要非 const 访问。
    const glm::vec3 world = const_cast<Transform&>(root->transform).WorldPosition3D();
    return WorldToCell(world);
}

u64 ParentEntityUid(const Entity& entity, const TransformOwnerMap& owners) {
    const Transform* parent = entity.transform.GetParent();
    if (parent == nullptr) {
        return 0;
    }
    const auto it = owners.find(parent);
    if (it == owners.end() || it->second == nullptr) {
        return 0;
    }
    return it->second->uid;
}

// 单实体内容指纹：复用 SceneSerializer 的实体片段 JSON（名称/标签/显隐/Transform/组件/_uid）。
std::string EntityFingerprint(Scene& scene, const Entity& entity) {
    return SceneSerializer::SaveEntityFragment(scene, {entity.id});
}

} // namespace

struct WorldHost::Impl {
    struct CellRuntime {
        EntityId rootId{};
        bool rootCreated = false;
        std::vector<EntityId> entities; // 不含 cell 根与地形子实体
        std::unordered_map<u64, EntityId> itemEntity; // 片段内预期 _uid → 场景实体
        Json items;                                   // 待挂载实体 JSON 数组（挂载完成后释放）
        std::vector<u64> itemUid;                     // 每项预期 _uid
        std::vector<u64> itemParentUid;               // 每项父 uid（0 = cell 根）
        usize nextIndex = 0;
        std::unordered_map<u64, u64> pendingParent; // 跨分块父链接：child uid → parent uid
        // M17.1 地形 tile（每 cell 至多一块；CPU 数据驻留供 TerrainOf/Save 使用）
        bool hasTerrain = false;
        bool terrainPending = false;
        TerrainTileData terrain;
        EntityId terrainEntity{};
        std::shared_ptr<Mesh> terrainMesh;
        bool prepareFailed = false;
        std::string lastError;
    };

    enum class StepResult { Finished, BlockedByBudget, Failed };

    StreamConfig config;
    int ioWorkers = 2;
    WorldIndex index;
    StreamScheduler scheduler;
    std::unique_ptr<CellIO> io;
    Scene* scene = nullptr;
    ResourceManager* resources = nullptr;
    const AssetManifest* manifest = nullptr;
    std::string worldPath;
    std::string worldDir;
    bool open = false;
    bool frozen = false;
    // 上次同步的实体快照：uid → 归属 cell / 父 uid / 内容指纹（自动脏检测用）。
    struct EntitySnapshot {
        CellCoord cell{};
        u64 parentUid = 0;
        std::string fingerprint;
    };

    std::unordered_map<CellCoord, CellRuntime, CellCoordHash> cells;
    std::unordered_set<CellCoord, CellCoordHash> dirty;
    std::unordered_set<CellCoord, CellCoordHash> terrainDirty;
    std::unordered_set<CellCoord, CellCoordHash> selectionPins;
    std::unordered_set<CellCoord, CellCoordHash> strokePins;
    std::function<void()> sceneRebuiltHook;
    std::unordered_map<u64, EntitySnapshot> snapshots;
    std::deque<CellCoord> mountWork;
    // 已随 cell 销毁、等待 FlushPendingDestroy 之后释放的 GPU 网格（避免实体未清时悬空）。
    std::vector<std::shared_ptr<Mesh>> retiredMeshes;

    void PrepareCellRuntime(const CellCoord& coord);
    void BindMountedEntity(Entity& entity);
    StepResult MountCellStep(const CellCoord& coord);
    bool LoadChunk(CellRuntime& rt, const CellCoord& coord, usize start, usize count);
    void MountWithinBudget();
    bool DestroyCellRuntime(const CellCoord& coord);
    void ReleaseRetiredMeshes();
    // M16.4
    void MarkDirtyInternal(const CellCoord& coord);
    void MarkTerrainDirtyInternal(const CellCoord& coord);
    void RefreshCellPin(const CellCoord& coord);
    void RefreshAllPins();
    void RecordSnapshotsForCell(const CellCoord& coord, const CellRuntime& rt);
    void RebuildSnapshotsInternal();
    void AdoptEntityIntoMountedCell(Entity& entity, const CellCoord& cell);
    [[nodiscard]] bool DetectSceneRebuilt() const;
    void OnSceneRebuiltInternal();
};

void WorldHost::Impl::PrepareCellRuntime(const CellCoord& coord) {
    CellRuntime rt;
    const CellPackage* package = scheduler.PackageOf(coord);
    const auto reject = [&rt, &coord, this](std::string message) {
        rt.prepareFailed = true;
        rt.lastError = std::move(message);
        cells[coord] = std::move(rt);
    };

    // M17.1：TERRAIN 段 v2（v1 旧包由 DecodeTerrainTile 只读兼容迁移；缺段合法）。
    if (package != nullptr) {
        if (const CellSegment* terrainSegment = package->Find(CellSegmentType::Terrain)) {
            TerrainTileData tile;
            std::string terrainError;
            if (!DecodeTerrainTile(terrainSegment->payload, tile, &terrainError)) {
                reject("TERRAIN 段解码失败: " + terrainError);
                return;
            }
            if (tile.cell != coord) {
                reject("TERRAIN 段的 cell 坐标 (" + std::to_string(tile.cell.x) + "," +
                       std::to_string(tile.cell.y) + ") 与包 cell (" + std::to_string(coord.x) +
                       "," + std::to_string(coord.y) + ") 不一致");
                return;
            }
            rt.hasTerrain = true;
            rt.terrainPending = true;
            rt.terrain = std::move(tile);
        }
    }

    const CellSegment* segment =
        package != nullptr ? package->Find(CellSegmentType::Entities) : nullptr;
    if (segment == nullptr) {
        // 无 ENTITIES 段合法（纯地形 cell 或空 cell）：只创建 cell 根。
        cells[coord] = std::move(rt);
        return;
    }

    const std::string text(segment->payload.begin(), segment->payload.end());
    const Json root = Json::parse(text, nullptr, false);
    if (root.is_discarded()) {
        reject("ENTITIES 段 JSON 语法错误");
        return;
    }
    if (!root.is_object()) {
        reject("ENTITIES 段根节点不是对象");
        return;
    }
    const auto versionIt = root.find("version");
    if (versionIt == root.end() || !versionIt->is_number_integer()) {
        reject("ENTITIES 段缺少整数 version");
        return;
    }
    const i64 version = versionIt->get<i64>();
    if (version != SceneSerializer::kVersion && version != SceneSerializer::kMinSupportedVersion) {
        reject("ENTITIES 段版本不认识: " + std::to_string(version));
        return;
    }
    const auto entitiesIt = root.find("entities");
    if (entitiesIt == root.end() || !entitiesIt->is_array()) {
        reject("ENTITIES 段缺少 entities 数组");
        return;
    }
    const Json& items = *entitiesIt;
    const usize n = items.size();
    rt.itemUid.resize(n, 0);
    rt.itemParentUid.resize(n, 0);

    std::unordered_map<u64, u64> serialToUid;
    std::unordered_set<u64> seenSerials;
    std::unordered_set<u64> seenUids;
    for (usize i = 0; i < n; ++i) {
        const Json& item = items[i];
        if (!item.is_object()) {
            reject("ENTITIES 段第 " + std::to_string(i) + " 项不是对象");
            return;
        }
        u64 serial = 0;
        const auto idIt = item.find("id");
        if (idIt == item.end() || !ReadPositiveInt(*idIt, serial)) {
            reject("ENTITIES 段第 " + std::to_string(i) + " 项缺少合法 id");
            return;
        }
        if (!seenSerials.insert(serial).second) {
            reject("ENTITIES 段实体 id 重复: " + std::to_string(serial));
            return;
        }
        u64 uid = 0;
        const auto uidIt = item.find("_uid");
        if (uidIt == item.end() || !ReadPositiveInt(*uidIt, uid)) {
            reject("ENTITIES 段第 " + std::to_string(i) + " 项缺少合法 _uid");
            return;
        }
        if (!seenUids.insert(uid).second) {
            reject("ENTITIES 段 _uid 重复: " + std::to_string(uid));
            return;
        }
        serialToUid.emplace(serial, uid);
        rt.itemUid[i] = uid;
    }
    for (usize i = 0; i < n; ++i) {
        rt.itemParentUid[i] = 0;
        const auto transformIt = items[i].find("transform");
        if (transformIt == items[i].end() || !transformIt->is_object()) {
            continue;
        }
        const auto parentIt = transformIt->find("parent");
        if (parentIt == transformIt->end()) {
            continue;
        }
        if (!parentIt->is_number_integer()) {
            reject("ENTITIES 段第 " + std::to_string(i) + " 项 transform.parent 不是整数");
            return;
        }
        const i64 parentSerial = parentIt->get<i64>();
        if (parentSerial <= 0) {
            continue;
        }
        const auto found = serialToUid.find(static_cast<u64>(parentSerial));
        // 父不在片段内 → 挂 cell 根（与 SceneSerializer 片段语义一致）。
        rt.itemParentUid[i] = (found == serialToUid.end()) ? 0 : found->second;
    }
    rt.items = items;
    cells[coord] = std::move(rt);
}

void WorldHost::Impl::BindMountedEntity(Entity& entity) {
    if (resources == nullptr) {
        // 无窗口/无资源宿主（无头自测）：不创建 GPU 图元网格，也不回填资源引用。
        return;
    }
    if (MeshRenderer* mesh = entity.Get<MeshRenderer>()) {
        if (mesh->ownedMesh == nullptr && mesh->modelPath.empty() && mesh->mesh == nullptr) {
            switch (mesh->primitive) {
                case MeshRenderer::Primitive::Plane:
                    mesh->mesh = PrimitiveMeshCache::Plane();
                    break;
                case MeshRenderer::Primitive::Terrain:
                    mesh->mesh = PrimitiveMeshCache::Terrain();
                    break;
                case MeshRenderer::Primitive::Box:
                default:
                    mesh->mesh = PrimitiveMeshCache::Box();
                    break;
            }
        }
    }
    if (resources != nullptr) {
        // 贴图/模型回填与编辑器 SceneTextureBinder 同口径（图元网格已在上方处理）。
        (void)BindEntityResources(entity, *resources, manifest);
    }
}

bool WorldHost::Impl::LoadChunk(CellRuntime& rt, const CellCoord& coord, usize start,
                                usize count) {
    const usize end = start + count;
    Json chunkRoot;
    chunkRoot["version"] = SceneSerializer::kVersion;
    Json& array = chunkRoot["entities"] = Json::array();
    for (usize i = start; i < end; ++i) {
        Json item = rt.items[i];
        const u64 parentUid = rt.itemParentUid[i];
        u32 localParent = 0;
        if (parentUid != 0) {
            for (usize j = start; j < end; ++j) {
                if (rt.itemUid[j] == parentUid) {
                    localParent = static_cast<u32>(j - start + 1);
                    break;
                }
            }
        }
        item["id"] = static_cast<u32>(i - start + 1);
        if (!item.contains("transform") || !item["transform"].is_object()) {
            item["transform"] = Json::object();
        }
        item["transform"]["parent"] = localParent;
        array.push_back(std::move(item));
    }

    std::unordered_set<EntityId, EntityIdHash> before;
    before.reserve(scene->EntityCount() + count);
    scene->ForEachEntity([&before](const Entity& entity) { before.insert(entity.id); });

    const std::string chunkText = chunkRoot.dump();
    usize loaded = 0;
    std::string error;
    if (!SceneSerializer::LoadEntityFragment(*scene, chunkText, &loaded, &error)) {
        rt.lastError = "实体片段加载失败: " + error;
        return false;
    }

    struct FreshEntity {
        EntityId id{};
        std::string name;
        u64 uid = 0;
    };
    std::vector<FreshEntity> fresh;
    fresh.reserve(count);
    scene->ForEachEntity([&before, &fresh](const Entity& entity) {
        if (!before.contains(entity.id)) {
            fresh.push_back(FreshEntity{entity.id, entity.name, entity.uid});
        }
    });
    if (fresh.size() != count) {
        rt.lastError = "实体挂载数量不符（期望 " + std::to_string(count) + "，实际 " +
                       std::to_string(fresh.size()) + "）";
        return false;
    }

    std::unordered_map<u64, usize> freshByUid;
    for (usize k = 0; k < fresh.size(); ++k) {
        freshByUid.emplace(fresh[k].uid, k);
    }
    std::vector<bool> used(fresh.size(), false);
    for (usize i = start; i < end; ++i) {
        const u64 expectedUid = rt.itemUid[i];
        usize match = fresh.size();
        const auto uidIt = freshByUid.find(expectedUid);
        if (uidIt != freshByUid.end() && !used[uidIt->second]) {
            match = uidIt->second;
        }
        if (match == fresh.size()) {
            // _uid 与场景既有实体冲突被改名：按名字兜底匹配剩余新建实体。
            const auto nameIt = rt.items[i].find("name");
            const std::string itemName =
                (nameIt != rt.items[i].end() && nameIt->is_string()) ? nameIt->get<std::string>()
                                                                     : std::string{};
            for (usize k = 0; k < fresh.size(); ++k) {
                if (!used[k] && fresh[k].name == itemName) {
                    match = k;
                    break;
                }
            }
        }
        if (match == fresh.size()) {
            rt.lastError = "实体 _uid 与场景既有实体冲突且无法按名字匹配";
            return false;
        }
        used[match] = true;
        rt.itemEntity.emplace(expectedUid, fresh[match].id);
        rt.entities.push_back(fresh[match].id);
    }
    for (usize i = start; i < end; ++i) {
        const auto it = rt.itemEntity.find(rt.itemUid[i]);
        if (it == rt.itemEntity.end()) {
            continue;
        }
        if (Entity* entity = scene->Find(it->second); entity != nullptr) {
            BindMountedEntity(*entity);
        }
    }

    Entity* rootEntity = rt.rootCreated ? scene->Find(rt.rootId) : nullptr;
    for (usize i = start; i < end; ++i) {
        const u64 uid = rt.itemUid[i];
        const u64 parentUid = rt.itemParentUid[i];
        const auto childIt = rt.itemEntity.find(uid);
        if (childIt == rt.itemEntity.end()) {
            continue;
        }
        Entity* child = scene->Find(childIt->second);
        if (child == nullptr) {
            continue;
        }
        if (parentUid == 0) {
            if (rootEntity != nullptr) {
                child->transform.SetParent(&rootEntity->transform);
            }
            continue;
        }
        bool parentInChunk = false;
        for (usize j = start; j < end; ++j) {
            if (rt.itemUid[j] == parentUid) {
                parentInChunk = true;
                break;
            }
        }
        if (parentInChunk) {
            continue; // SceneSerializer 已按分块内本地父序号绑定
        }
        const auto parentIt = rt.itemEntity.find(parentUid);
        if (parentIt != rt.itemEntity.end()) {
            if (Entity* parent = scene->Find(parentIt->second); parent != nullptr) {
                child->transform.SetParent(&parent->transform);
            }
        } else {
            rt.pendingParent[uid] = parentUid;
        }
    }
    for (auto it = rt.pendingParent.begin(); it != rt.pendingParent.end();) {
        const auto childIt = rt.itemEntity.find(it->first);
        const auto parentIt = rt.itemEntity.find(it->second);
        if (childIt != rt.itemEntity.end() && parentIt != rt.itemEntity.end()) {
            Entity* child = scene->Find(childIt->second);
            Entity* parent = scene->Find(parentIt->second);
            if (child != nullptr && parent != nullptr) {
                child->transform.SetParent(&parent->transform);
            }
            it = rt.pendingParent.erase(it);
        } else {
            ++it;
        }
    }
    (void)coord;
    return true;
}

WorldHost::Impl::StepResult WorldHost::Impl::MountCellStep(const CellCoord& coord) {
    const auto it = cells.find(coord);
    if (it == cells.end()) {
        return StepResult::Failed;
    }
    CellRuntime& rt = it->second;
    if (rt.prepareFailed) {
        return StepResult::Failed;
    }
    if (!rt.rootCreated) {
        if (scheduler.RemainingEntityBudget() < 1) {
            return StepResult::BlockedByBudget;
        }
        if (!scheduler.TryConsumeMountBudget(1, 0)) {
            return StepResult::BlockedByBudget;
        }
        Entity& root = scene->CreateEntity(CellRootName(coord), "world_cell");
        // cell 根是内部组织节点：uid 置 0（不占 uid 空间、FindByUid 不命中），
        // 避免根实体自动分配的 uid 与包内实体的 _uid 冲突（M16.4 打包的实体可能连续编号）。
        root.uid = 0;
        rt.rootId = root.id;
        rt.rootCreated = true;
    }

    // M17.1：地形 tile → CPU 网格 → GPU 网格（扣 1 实体 + 1 GPU 预算）→ 地形子实体。
    // 无 ResourceManager（无窗口测试）时不创建 GPU 网格，仅保留 CPU tile 与实体。
    if (rt.terrainPending) {
        if (scheduler.RemainingEntityBudget() < 1 || scheduler.RemainingGpuBudget() < 1) {
            return StepResult::BlockedByBudget;
        }
        if (!scheduler.TryConsumeMountBudget(1, 1)) {
            return StepResult::BlockedByBudget;
        }
        std::shared_ptr<Mesh> mesh;
        if (resources != nullptr) {
            mesh = Mesh::Create(MakeTerrainTileMeshData(rt.terrain));
            if (mesh == nullptr) {
                rt.lastError = "地形 tile 网格创建失败（GPU 资源不足或数据非法）";
                return StepResult::Failed;
            }
        }
        Entity& terrainEntity = scene->CreateEntity(TerrainEntityName(coord), "world_terrain");
        terrainEntity.uid = 0; // 宿主内部实体，不占 uid 空间（同 cell 根）
        MeshRenderer& terrainRenderer = terrainEntity.Add<MeshRenderer>();
        terrainRenderer.size = glm::vec3{1.0f, 1.0f, 1.0f};
        ApplyTerrainRendererMaterial(terrainRenderer, rt.terrain, resources, coord, true);
        terrainRenderer.ownedMesh = mesh;
        terrainRenderer.mesh = mesh.get();
        if (Entity* rootEntity = scene->Find(rt.rootId); rootEntity != nullptr) {
            terrainEntity.transform.SetParent(&rootEntity->transform);
        }
        rt.terrainEntity = terrainEntity.id;
        rt.terrainMesh = std::move(mesh);
        rt.terrainPending = false;
        // CPU tile 数据驻留（供 TerrainOf / 地形脏保存使用），不再释放。
    }

    const usize total = rt.items.is_array() ? rt.items.size() : 0;
    while (rt.nextIndex < total) {
        const int remEntity = scheduler.RemainingEntityBudget();
        const int remGpu = scheduler.RemainingGpuBudget();
        if (remEntity < 1) {
            return StepResult::BlockedByBudget;
        }
        usize count = 0;
        int gpuSum = 0;
        while (rt.nextIndex + count < total && static_cast<int>(count) < remEntity) {
            const int gpuCost = EntityGpuCost(rt.items[rt.nextIndex + count]);
            if (gpuSum + gpuCost > remGpu) {
                break;
            }
            gpuSum += gpuCost;
            ++count;
        }
        if (count == 0) {
            return StepResult::BlockedByBudget;
        }
        if (!scheduler.TryConsumeMountBudget(static_cast<int>(count), gpuSum)) {
            return StepResult::BlockedByBudget;
        }
        if (!LoadChunk(rt, coord, rt.nextIndex, count)) {
            return StepResult::Failed;
        }
        rt.nextIndex += count;
    }

    if (!rt.pendingParent.empty()) {
        Entity* rootEntity = scene->Find(rt.rootId);
        for (const auto& [childUid, parentUid] : rt.pendingParent) {
            (void)parentUid;
            const auto childIt = rt.itemEntity.find(childUid);
            if (childIt != rt.itemEntity.end()) {
                if (Entity* child = scene->Find(childIt->second);
                    child != nullptr && rootEntity != nullptr) {
                    child->transform.SetParent(&rootEntity->transform);
                }
            }
        }
        GS_LOG_WARN("世界: cell ({},{}) 有 {} 个实体的父未找到，已挂到 cell 根", coord.x, coord.y,
                    rt.pendingParent.size());
        rt.pendingParent.clear();
    }
    // M16.4：挂载完成的实体记为基线快照（自动脏检测据此区分"流送挂载"与"用户新建/修改"）。
    RecordSnapshotsForCell(coord, rt);
    return StepResult::Finished;
}

void WorldHost::Impl::MountWithinBudget() {
    if (scene == nullptr) {
        return;
    }
    const std::vector<CellCoord> mountable = scheduler.MountQueue(); // 拷贝：BeginMount 会改队列
    usize cursor = 0;
    for (;;) {
        while (!mountWork.empty() && scheduler.StateOf(mountWork.front()) != CellState::Mounting) {
            mountWork.pop_front();
        }
        if (mountWork.empty()) {
            bool started = false;
            while (cursor < mountable.size()) {
                const CellCoord coord = mountable[cursor++];
                if (scheduler.StateOf(coord) != CellState::Decoded) {
                    continue;
                }
                if (scheduler.RemainingEntityBudget() <= 0) {
                    return; // 预算耗尽，下帧再开新 cell
                }
                if (!scheduler.BeginMount(coord)) {
                    continue;
                }
                PrepareCellRuntime(coord);
                mountWork.push_back(coord);
                started = true;
                break;
            }
            if (!started) {
                return;
            }
        }
        const CellCoord coord = mountWork.front();
        const StepResult result = MountCellStep(coord);
        if (result == StepResult::Finished) {
            scheduler.NotifyMounted(coord);
            const auto it = cells.find(coord);
            if (it != cells.end()) {
                it->second.items = Json();
                it->second.itemUid.clear();
                it->second.itemParentUid.clear();
                it->second.pendingParent.clear();
                it->second.itemEntity.clear();
            }
            mountWork.pop_front();
            continue;
        }
        if (result == StepResult::BlockedByBudget) {
            return;
        }
        // 挂载失败：销毁已创建部分、释放调度状态并进入重试冷却。
        std::string reason = "未知错误";
        const auto it = cells.find(coord);
        if (it != cells.end() && !it->second.lastError.empty()) {
            reason = it->second.lastError;
        }
        DestroyCellRuntime(coord);
        scene->FlushPendingDestroy();
        ReleaseRetiredMeshes();
        mountWork.pop_front();
        scheduler.NotifyMountFailed(coord);
        GS_LOG_ERROR("世界: cell ({},{}) 挂载失败: {}", coord.x, coord.y, reason);
    }
}

bool WorldHost::Impl::DestroyCellRuntime(const CellCoord& coord) {
    const auto it = cells.find(coord);
    if (it == cells.end()) {
        return false;
    }
    if (scene != nullptr) {
        // M16.4：随 cell 卸载的实体不是用户删除，先清快照避免 SyncAfterEdit 误标脏。
        for (const EntityId id : it->second.entities) {
            if (Entity* entity = scene->Find(id); entity != nullptr) {
                snapshots.erase(entity->uid);
            }
        }
        if (!it->second.terrainEntity.IsNull() && scene->Find(it->second.terrainEntity) != nullptr) {
            scene->DestroyEntity(it->second.terrainEntity);
        }
        for (const EntityId id : it->second.entities) {
            if (scene->Find(id) != nullptr) {
                scene->DestroyEntity(id);
            }
        }
        if (!it->second.rootId.IsNull() && scene->Find(it->second.rootId) != nullptr) {
            scene->DestroyEntity(it->second.rootId);
        }
    }
    if (it->second.terrainMesh != nullptr) {
        retiredMeshes.push_back(std::move(it->second.terrainMesh));
    }
    cells.erase(it);
    return true;
}

void WorldHost::Impl::ReleaseRetiredMeshes() { retiredMeshes.clear(); }

WorldHost::WorldHost(StreamConfig streamConfig, int ioWorkers) : m_Impl(std::make_unique<Impl>()) {
    m_Impl->ioWorkers = ioWorkers < 1 ? 1 : ioWorkers;
    m_Impl->scheduler.SetConfig(streamConfig);
    m_Impl->config = m_Impl->scheduler.Config();
}

WorldHost::~WorldHost() { Close(); }

bool WorldHost::Open(const std::string& worldPath, Scene& scene, ResourceManager* resources,
                     const AssetManifest* manifest) {
    Impl& d = *m_Impl;
    if (d.open) {
        Close();
    }
    WorldIndex loaded;
    std::string error;
    if (!WorldIndex::Load(worldPath, loaded, &error)) {
        // 保持未打开状态（与失败前的旧世界不混用）。
        d.cells.clear();
        d.mountWork.clear();
        d.dirty.clear();
        d.terrainDirty.clear();
        d.selectionPins.clear();
        d.strokePins.clear();
        d.snapshots.clear();
        d.sceneRebuiltHook = {};
        d.retiredMeshes.clear();
        if (d.io) {
            d.io->Shutdown();
            d.io.reset();
        }
        d.scheduler.Reset();
        d.index = WorldIndex{};
        d.scene = nullptr;
        d.resources = nullptr;
        d.manifest = nullptr;
        d.open = false;
        d.frozen = false;
        return false;
    }
    d.index = std::move(loaded);
    d.worldPath = worldPath;
    d.worldDir = ParentDirectory(worldPath);
    d.scene = &scene;
    d.resources = resources;
    d.manifest = manifest;
    d.frozen = false;
    d.dirty.clear();
    d.terrainDirty.clear();
    d.selectionPins.clear();
    d.strokePins.clear();
    d.snapshots.clear();
    d.cells.clear();
    d.mountWork.clear();
    d.scheduler.SetConfig(d.config);
    d.scheduler.SetWorld(d.index);
    d.io = std::make_unique<CellIO>(d.ioWorkers);
    d.open = true;
    const StreamConfig& cfg = d.scheduler.Config();
    GS_LOG_INFO(
        "世界已打开: {}（{} 个 cell，cell 边长 {:.1f} m，加载环 {} / 卸载环 {} / 延迟 {:.2f}s，"
        "预算 实体 {} / GPU {} / 包 {}，IO worker {}）",
        worldPath, d.index.CellCount(), kWorldCellSize, cfg.loadRadius, cfg.unloadRadius,
        cfg.unloadDelaySec, cfg.budget.entitiesPerFrame, cfg.budget.gpuResourcesPerFrame,
        cfg.budget.packagesPerFrame, d.ioWorkers);
    return true;
}

void WorldHost::Close() {
    Impl& d = *m_Impl;
    if (d.scene != nullptr && !d.cells.empty()) {
        for (auto& [coord, rt] : d.cells) {
            (void)coord;
            if (!rt.terrainEntity.IsNull() && d.scene->Find(rt.terrainEntity) != nullptr) {
                d.scene->DestroyEntity(rt.terrainEntity);
            }
            for (const EntityId id : rt.entities) {
                if (d.scene->Find(id) != nullptr) {
                    d.scene->DestroyEntity(id);
                }
            }
            if (!rt.rootId.IsNull() && d.scene->Find(rt.rootId) != nullptr) {
                d.scene->DestroyEntity(rt.rootId);
            }
            if (rt.terrainMesh != nullptr) {
                d.retiredMeshes.push_back(std::move(rt.terrainMesh));
            }
        }
        d.scene->FlushPendingDestroy();
    }
    d.ReleaseRetiredMeshes();
    d.cells.clear();
    d.mountWork.clear();
    d.dirty.clear();
    d.terrainDirty.clear();
    d.selectionPins.clear();
    d.strokePins.clear();
    d.snapshots.clear();
    d.sceneRebuiltHook = {};
    if (d.io) {
        d.io->Shutdown();
        d.io.reset();
    }
    d.scheduler.Reset();
    d.index = WorldIndex{};
    d.worldPath.clear();
    d.worldDir.clear();
    d.scene = nullptr;
    d.resources = nullptr;
    d.manifest = nullptr;
    d.open = false;
    d.frozen = false;
}

bool WorldHost::IsOpen() const noexcept { return m_Impl->open; }

const WorldIndex& WorldHost::Index() const noexcept { return m_Impl->index; }

const StreamConfig& WorldHost::Config() const noexcept { return m_Impl->scheduler.Config(); }

void WorldHost::SetConfig(const StreamConfig& config) {
    m_Impl->scheduler.SetConfig(config);
    m_Impl->config = m_Impl->scheduler.Config();
}

StreamScheduler& WorldHost::Scheduler() noexcept { return m_Impl->scheduler; }

const StreamScheduler& WorldHost::Scheduler() const noexcept { return m_Impl->scheduler; }

void WorldHost::Update(const glm::vec3& anchor, float dt) {
    Impl& d = *m_Impl;
    if (!d.open || d.scene == nullptr || d.frozen) {
        return;
    }
    // M16.4：场景被整场重载（结构撤销/重做、播放停止）→ 先按当前场景重挂运行态。
    if (d.DetectSceneRebuilt()) {
        d.OnSceneRebuiltInternal();
    }
    // 2) 收割已完成的 CellIO 结果 → 调度待收割队列（Update 内按 packagesPerFrame 处理）
    if (d.io != nullptr) {
        std::vector<CellIoResult> results = d.io->Pump();
        for (CellIoResult& result : results) {
            d.scheduler.PushIoResult(result.coord, result.ok, std::move(result.package),
                                     std::move(result.error));
        }
    }
    // 2) 状态机推进
    d.scheduler.Update(anchor, dt);
    // 3) 提交本帧新进入 IoInFlight 的 cell
    if (d.io != nullptr) {
        const std::vector<CellCoord> submits = d.scheduler.SubmitQueue(); // 拷贝：队列下次刷新
        for (const CellCoord& coord : submits) {
            const WorldCellEntry* entry = d.index.Find(coord);
            if (entry == nullptr) {
                continue;
            }
            d.io->Submit(coord, JoinWorldPath(d.worldDir, entry->package));
        }
    }
    // 4) 卸载：销毁 cell 根子树 → 确认归还（立即 FlushPendingDestroy）
    const std::vector<CellCoord> unmounts = d.scheduler.UnmountQueue(); // 拷贝
    bool destroyed = false;
    for (const CellCoord& coord : unmounts) {
        if (d.scheduler.StateOf(coord) != CellState::Unloading) {
            continue;
        }
        if (d.DestroyCellRuntime(coord)) {
            destroyed = true;
        }
        d.scheduler.NotifyUnmounted(coord);
    }
    if (destroyed) {
        d.scene->FlushPendingDestroy();
        d.ReleaseRetiredMeshes();
    }
    // 5) 预算内挂载
    d.MountWithinBudget();
}

void WorldHost::SetFrozen(bool frozen) { m_Impl->frozen = frozen; }

bool WorldHost::IsFrozen() const noexcept { return m_Impl->frozen; }

void WorldHost::MarkDirty(const CellCoord& coord) {
    Impl& d = *m_Impl;
    if (!d.open) {
        return;
    }
    d.MarkDirtyInternal(coord);
}

bool WorldHost::IsDirty(const CellCoord& coord) const noexcept {
    return m_Impl->dirty.contains(coord);
}

std::vector<CellCoord> WorldHost::DirtyCells() const {
    std::vector<CellCoord> out(m_Impl->dirty.begin(), m_Impl->dirty.end());
    std::sort(out.begin(), out.end());
    return out;
}

bool WorldHost::IsCellPinned(const CellCoord& coord) const noexcept {
    return m_Impl->scheduler.IsPinned(coord);
}

const TerrainTileData* WorldHost::TerrainOf(const CellCoord& coord) const noexcept {
    const Impl& d = *m_Impl;
    const auto it = d.cells.find(coord);
    if (it == d.cells.end() || !it->second.hasTerrain) {
        return nullptr;
    }
    return &it->second.terrain;
}

void WorldHost::MarkTerrainDirty(const CellCoord& coord) {
    Impl& d = *m_Impl;
    if (!d.open) {
        return;
    }
    d.MarkTerrainDirtyInternal(coord);
}

bool WorldHost::IsTerrainDirty(const CellCoord& coord) const noexcept {
    return m_Impl->terrainDirty.contains(coord);
}

std::vector<CellCoord> WorldHost::TerrainDirtyCells() const {
    std::vector<CellCoord> out(m_Impl->terrainDirty.begin(), m_Impl->terrainDirty.end());
    std::sort(out.begin(), out.end());
    return out;
}

bool WorldHost::SetTerrainTile(const CellCoord& coord, TerrainTileData tile) {
    return SetTerrainTileData(coord, std::move(tile), true);
}

bool WorldHost::SetTerrainTileData(const CellCoord& coord, TerrainTileData tile, bool markDirty) {
    Impl& d = *m_Impl;
    if (!d.open || d.scene == nullptr || tile.cell != coord) {
        return false;
    }
    const auto it = d.cells.find(coord);
    if (it == d.cells.end() || !it->second.hasTerrain) {
        return false;
    }
    Impl::CellRuntime& rt = it->second;
    rt.terrain = std::move(tile);
    if (Entity* terrainEntity =
            rt.terrainEntity.IsNull() ? nullptr : d.scene->Find(rt.terrainEntity);
        terrainEntity != nullptr) {
        if (MeshRenderer* renderer = terrainEntity->Get<MeshRenderer>(); renderer != nullptr) {
            ApplyTerrainRendererMaterial(*renderer, rt.terrain, d.resources, coord, false);
        }
    }
    if (markDirty) {
        d.MarkTerrainDirtyInternal(coord);
    }
    return true;
}

void WorldHost::SetTerrainStrokePins(const std::vector<CellCoord>& cells) {
    Impl& d = *m_Impl;
    if (!d.open) {
        return;
    }
    std::unordered_set<CellCoord, CellCoordHash> next(cells.begin(), cells.end());
    if (next == d.strokePins) {
        return;
    }
    std::vector<CellCoord> affected(d.strokePins.begin(), d.strokePins.end());
    for (const CellCoord& coord : next) {
        if (!d.strokePins.contains(coord)) {
            affected.push_back(coord);
        }
    }
    d.strokePins = std::move(next);
    for (const CellCoord& coord : affected) {
        d.RefreshCellPin(coord);
    }
}

void WorldHost::SetSceneRebuiltCallback(std::function<void()> callback) {
    m_Impl->sceneRebuiltHook = std::move(callback);
}

// ---- M17.2 地形 LOD 运行态接口 -------------------------------------------------

std::vector<CellCoord> WorldHost::TerrainCells() const {
    const Impl& d = *m_Impl;
    std::vector<CellCoord> out;
    if (!d.open || d.scene == nullptr) {
        return out;
    }
    for (const auto& [coord, rt] : d.cells) {
        if (!rt.hasTerrain || rt.terrainPending || rt.terrainEntity.IsNull()) {
            continue;
        }
        if (d.scene->Find(rt.terrainEntity) != nullptr) {
            out.push_back(coord);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

EntityId WorldHost::TerrainEntityOf(const CellCoord& coord) const noexcept {
    const Impl& d = *m_Impl;
    if (!d.open || d.scene == nullptr) {
        return EntityId{};
    }
    const auto it = d.cells.find(coord);
    if (it == d.cells.end() || !it->second.hasTerrain || it->second.terrainPending ||
        it->second.terrainEntity.IsNull()) {
        return EntityId{};
    }
    return d.scene->Find(it->second.terrainEntity) != nullptr ? it->second.terrainEntity
                                                              : EntityId{};
}

bool WorldHost::ReplaceTerrainMesh(const CellCoord& coord, const MeshData& data) {
    Impl& d = *m_Impl;
    if (!d.open || d.scene == nullptr || data.vertices.empty() || data.indices.empty()) {
        return false;
    }
    const auto it = d.cells.find(coord);
    if (it == d.cells.end() || !it->second.hasTerrain || it->second.terrainPending) {
        return false;
    }
    Impl::CellRuntime& rt = it->second;
    Entity* terrain = rt.terrainEntity.IsNull() ? nullptr : d.scene->Find(rt.terrainEntity);
    if (terrain == nullptr) {
        return false;
    }
    MeshRenderer* renderer = terrain->Get<MeshRenderer>();
    if (renderer == nullptr) {
        return false;
    }
    if (d.resources == nullptr) {
        return true; // 无头模式不创建 GPU 网格，校验通过即视为替换成功
    }
    std::shared_ptr<Mesh> newMesh = Mesh::Create(data);
    if (newMesh == nullptr) {
        GS_LOG_ERROR("世界: cell ({},{}) 地形 LOD 网格替换失败", coord.x, coord.y);
        return false;
    }
    rt.terrainMesh = std::move(newMesh);
    renderer->ownedMesh = rt.terrainMesh;
    renderer->mesh = rt.terrainMesh.get();
    return true;
}

void WorldHost::Impl::MarkDirtyInternal(const CellCoord& coord) {
    dirty.insert(coord);
    RefreshCellPin(coord);
}

void WorldHost::Impl::MarkTerrainDirtyInternal(const CellCoord& coord) {
    terrainDirty.insert(coord);
    RefreshCellPin(coord);
}

void WorldHost::Impl::RefreshCellPin(const CellCoord& coord) {
    scheduler.SetPinned(coord, dirty.contains(coord) || terrainDirty.contains(coord) ||
                                   selectionPins.contains(coord) || strokePins.contains(coord));
}

void WorldHost::Impl::RefreshAllPins() {
    for (const WorldCellEntry& entry : index.cells) {
        RefreshCellPin(entry.coord);
    }
}

void WorldHost::Impl::RecordSnapshotsForCell(const CellCoord& coord, const CellRuntime& rt) {
    if (scene == nullptr) {
        return;
    }
    TransformOwnerMap owners;
    bool ownersBuilt = false;
    for (const EntityId id : rt.entities) {
        Entity* entity = scene->Find(id);
        if (entity == nullptr || entity->uid == 0) {
            continue;
        }
        if (!ownersBuilt) {
            owners = BuildTransformOwners(*scene);
            ownersBuilt = true;
        }
        EntitySnapshot snap;
        snap.cell = coord;
        snap.parentUid = ParentEntityUid(*entity, owners);
        snap.fingerprint = EntityFingerprint(*scene, *entity);
        snapshots[entity->uid] = std::move(snap);
    }
}

void WorldHost::Impl::AdoptEntityIntoMountedCell(Entity& entity, const CellCoord& cell) {
    if (scene == nullptr) {
        return;
    }
    const auto it = cells.find(cell);
    if (it == cells.end() || !it->second.rootCreated) {
        return;
    }
    CellRuntime& rt = it->second;
    // 新建的顶层实体挂到 cell 根下（cell 根恒在原点、恒等变换，世界位置不变），
    // 使其随 cell 卸载 / 保存归入同一 cell。
    if (entity.transform.GetParent() == nullptr) {
        if (Entity* root = scene->Find(rt.rootId); root != nullptr) {
            entity.transform.SetParent(&root->transform);
        }
    }
    if (std::find(rt.entities.begin(), rt.entities.end(), entity.id) == rt.entities.end()) {
        rt.entities.push_back(entity.id);
    }
    if (entity.uid != 0) {
        rt.itemEntity.emplace(entity.uid, entity.id);
    }
}

void WorldHost::Impl::RebuildSnapshotsInternal() {
    snapshots.clear();
    if (scene == nullptr) {
        return;
    }
    const TransformOwnerMap owners = BuildTransformOwners(*scene);
    scene->ForEachEntity([this, &owners](Entity& entity) {
        if (IsInternalWorldEntity(entity) || entity.uid == 0) {
            return;
        }
        EntitySnapshot snap;
        snap.cell = DetermineEntityCell(entity, owners);
        snap.parentUid = ParentEntityUid(entity, owners);
        snap.fingerprint = EntityFingerprint(*scene, entity);
        snapshots.emplace(entity.uid, std::move(snap));
    });
}

bool WorldHost::Impl::DetectSceneRebuilt() const {
    if (!open || scene == nullptr) {
        return false;
    }
    for (const auto& [coord, rt] : cells) {
        if (!rt.rootCreated) {
            continue;
        }
        const Entity* root = scene->Find(rt.rootId);
        if (root == nullptr || root->tag != "world_cell" || root->name != CellRootName(coord)) {
            return true;
        }
    }
    return false;
}

bool WorldHost::SyncAfterEdit() {
    Impl& d = *m_Impl;
    if (!d.open || d.scene == nullptr) {
        return false;
    }
    if (d.DetectSceneRebuilt()) {
        d.OnSceneRebuiltInternal();
    }
    Scene& scene = *d.scene;
    const TransformOwnerMap owners = BuildTransformOwners(scene);
    std::unordered_set<u64> seen;
    std::vector<Entity*> ordinary;
    scene.ForEachEntity([&](Entity& entity) {
        if (IsInternalWorldEntity(entity) || entity.uid == 0) {
            return;
        }
        seen.insert(entity.uid);
        ordinary.push_back(&entity);
    });

    const auto isCellRootParent = [&owners](const Transform* parent) {
        if (parent == nullptr) {
            return true; // 顶层：可直接挂到目标 cell 根
        }
        const auto it = owners.find(parent);
        return it != owners.end() && it->second != nullptr &&
               (it->second->tag == "world_cell" || it->second->tag == "world_terrain");
    };
    const auto claimIntoCell = [&](Entity& entity, const CellCoord& cell) {
        const auto rtIt = d.cells.find(cell);
        if (rtIt == d.cells.end() || !rtIt->second.rootCreated) {
            return;
        }
        Impl::CellRuntime& rt = rtIt->second;
        if (std::find(rt.entities.begin(), rt.entities.end(), entity.id) != rt.entities.end()) {
            return;
        }
        // 仅改挂「顶层或挂在某个 cell 根下」的实体；普通父子保持不动（子树整体归属）。
        if (isCellRootParent(entity.transform.GetParent())) {
            if (Entity* root = scene.Find(rt.rootId); root != nullptr) {
                entity.transform.SetParent(&root->transform);
            }
        }
        rt.entities.push_back(entity.id);
        if (entity.uid != 0) {
            rt.itemEntity.emplace(entity.uid, entity.id);
        }
    };
    const auto detachFromCell = [&d](Entity& entity, const CellCoord& cell) {
        const auto rtIt = d.cells.find(cell);
        if (rtIt == d.cells.end()) {
            return;
        }
        auto& ids = rtIt->second.entities;
        ids.erase(std::remove(ids.begin(), ids.end(), entity.id), ids.end());
        rtIt->second.itemEntity.erase(entity.uid);
    };

    bool changed = false;
    for (Entity* entity : ordinary) {
        const CellCoord cell = DetermineEntityCell(*entity, owners);
        // 分帧挂载中的 cell：实体可能只挂了一部分（基线快照尚未记录），跳过避免误判为
        // 「用户新建/修改」；MountCellStep 完成时由 RecordSnapshotsForCell 统一记基线。
        if (d.scheduler.StateOf(cell) == CellState::Mounting) {
            continue;
        }
        const u64 parentUid = ParentEntityUid(*entity, owners);
        const std::string fingerprint = EntityFingerprint(scene, *entity);
        auto it = d.snapshots.find(entity->uid);
        if (it == d.snapshots.end()) {
            // 场景中出现的新实体（用户创建/复制等）：归属 cell 标脏 + 常驻。
            d.MarkDirtyInternal(cell);
            d.AdoptEntityIntoMountedCell(*entity, cell);
            d.snapshots.emplace(entity->uid, Impl::EntitySnapshot{cell, parentUid, fingerprint});
            changed = true;
            continue;
        }
        const CellCoord oldCell = it->second.cell;
        if (oldCell != cell || it->second.parentUid != parentUid ||
            it->second.fingerprint != fingerprint) {
            if (oldCell != cell) {
                // 跨 cell 移动（子树根世界中心换 cell）：旧/新 cell 都标脏，实体从旧 cell
                // 运行态摘除（不销毁），落到目标 cell 后由下方认领逻辑重挂到新 cell 根。
                detachFromCell(*entity, oldCell);
                d.MarkDirtyInternal(oldCell);
                d.MarkDirtyInternal(cell);
                it->second.cell = cell;
            }
            if (it->second.parentUid != parentUid) {
                d.MarkDirtyInternal(cell);
                it->second.parentUid = parentUid;
            }
            if (it->second.fingerprint != fingerprint) {
                d.MarkDirtyInternal(cell);
                it->second.fingerprint = fingerprint;
            }
            changed = true;
        }
        // 目标 cell 已挂载但运行态未收录（新建时 cell 未加载 / 跨 cell 移动的落点之后才挂载）：
        // 认领进运行态并挂到 cell 根，之后随该 cell 的卸载而卸载。
        claimIntoCell(*entity, cell);
    }

    // 场景里消失的实体（用户删除）：原归属 cell 标脏，并从未保存的运行态里摘除。
    for (auto it = d.snapshots.begin(); it != d.snapshots.end();) {
        if (seen.contains(it->first)) {
            ++it;
            continue;
        }
        const CellCoord cell = it->second.cell;
        const u64 uid = it->first;
        d.MarkDirtyInternal(cell);
        const auto rtIt = d.cells.find(cell);
        if (rtIt != d.cells.end()) {
            rtIt->second.itemEntity.erase(uid);
            auto& ids = rtIt->second.entities;
            ids.erase(std::remove_if(ids.begin(), ids.end(),
                                     [&scene, uid](EntityId id) {
                                         Entity* entity = scene.Find(id);
                                         return entity == nullptr || entity->uid == uid;
                                     }),
                      ids.end());
        }
        it = d.snapshots.erase(it);
        changed = true;
    }
    return changed;
}

void WorldHost::SyncSelectionPins(const std::vector<EntityId>& selected) {
    Impl& d = *m_Impl;
    if (!d.open || d.scene == nullptr) {
        return;
    }
    std::unordered_set<CellCoord, CellCoordHash> next;
    TransformOwnerMap owners;
    bool ownersBuilt = false;
    for (const EntityId id : selected) {
        Entity* entity = d.scene->Find(id);
        if (entity == nullptr || IsInternalWorldEntity(*entity)) {
            continue;
        }
        if (!ownersBuilt) {
            owners = BuildTransformOwners(*d.scene);
            ownersBuilt = true;
        }
        next.insert(DetermineEntityCell(*entity, owners));
    }
    if (next == d.selectionPins) {
        return;
    }
    d.selectionPins = std::move(next);
    d.RefreshAllPins();
}

void WorldHost::OnSceneRebuilt() { m_Impl->OnSceneRebuiltInternal(); }

void WorldHost::Impl::OnSceneRebuiltInternal() {
    if (!open || scene == nullptr) {
        return;
    }
    // 保留旧地形网格与驻留 CPU tile（按 cell 坐标），重挂时直接交给新地形实体（ownedMesh）。
    std::unordered_map<CellCoord, std::shared_ptr<Mesh>, CellCoordHash> carriedMeshes;
    std::unordered_map<CellCoord, TerrainTileData, CellCoordHash> carriedTiles;
    for (auto& [coord, rt] : cells) {
        if (rt.terrainMesh != nullptr) {
            carriedMeshes.emplace(coord, rt.terrainMesh);
        }
        if (rt.hasTerrain) {
            carriedTiles.emplace(coord, rt.terrain);
        }
    }
    const usize oldCellCount = cells.size();

    struct ScannedRoot {
        EntityId rootId{};
        std::vector<EntityId> entities;
        EntityId terrainId{};
    };
    std::map<CellCoord, ScannedRoot> roots;
    std::vector<Entity*> ordinary;
    std::vector<Entity*> terrainEntities;
    scene->ForEachEntity([&](Entity& entity) {
        if (entity.tag == "world_cell") {
            CellCoord coord{};
            if (ParseCellName(entity.name, "cell_", coord)) {
                roots[coord].rootId = entity.id;
            }
            return;
        }
        if (entity.tag == "world_terrain") {
            terrainEntities.push_back(&entity);
            return;
        }
        if (entity.uid == 0) {
            return;
        }
        ordinary.push_back(&entity);
    });

    const TransformOwnerMap owners = BuildTransformOwners(*scene);
    const auto rootCoordOf = [&owners](const Entity& entity, CellCoord& out) -> bool {
        const Entity* cur = &entity;
        while (const Transform* parent = cur->transform.GetParent()) {
            const auto it = owners.find(parent);
            if (it == owners.end() || it->second == nullptr) {
                break;
            }
            cur = it->second;
            if (cur->tag == "world_cell") {
                CellCoord coord{};
                if (ParseCellName(cur->name, "cell_", coord)) {
                    out = coord;
                    return true;
                }
                return false;
            }
        }
        return false;
    };
    const auto byOrder = [](const Entity* a, const Entity* b) {
        if (a->order != b->order) {
            return a->order < b->order;
        }
        return a->id.index < b->id.index;
    };
    std::sort(ordinary.begin(), ordinary.end(), byOrder);
    std::sort(terrainEntities.begin(), terrainEntities.end(), byOrder);

    for (Entity* entity : ordinary) {
        CellCoord coord{};
        if (rootCoordOf(*entity, coord)) {
            auto it = roots.find(coord);
            if (it == roots.end()) {
                it = roots.emplace(coord, ScannedRoot{}).first;
            }
            if (!it->second.rootId.IsNull()) {
                it->second.entities.push_back(entity->id);
            }
        }
    }
    for (Entity* entity : terrainEntities) {
        CellCoord coord{};
        if (rootCoordOf(*entity, coord)) {
            const auto it = roots.find(coord);
            if (it != roots.end() && it->second.terrainId.IsNull()) {
                it->second.terrainId = entity->id;
            }
        }
    }

    // 用当前场景重建全部运行态。
    cells.clear();
    mountWork.clear();
    for (const auto& [coord, info] : roots) {
        if (info.rootId.IsNull()) {
            continue;
        }
        CellRuntime rt;
        rt.rootId = info.rootId;
        rt.rootCreated = true;
        rt.entities = info.entities;
        rt.terrainEntity = info.terrainId;
        for (const EntityId id : rt.entities) {
            if (Entity* entity = scene->Find(id); entity != nullptr && entity->uid != 0) {
                rt.itemEntity.emplace(entity->uid, entity->id);
            }
        }
        if (!rt.terrainEntity.IsNull()) {
            rt.terrainPending = false;
            bool haveTile = false;
            if (const auto tileIt = carriedTiles.find(coord); tileIt != carriedTiles.end()) {
                rt.terrain = tileIt->second;
                haveTile = true;
            } else {
                // 旧 tile 已不在：从调度器缓存包里的 TERRAIN 段重建（无包时留空，不致命）。
                const CellPackage* pkg = scheduler.PackageOf(coord);
                const CellSegment* seg =
                    pkg != nullptr ? pkg->Find(CellSegmentType::Terrain) : nullptr;
                TerrainTileData tile;
                if (seg != nullptr && DecodeTerrainTile(seg->payload, tile) && tile.cell == coord) {
                    rt.terrain = std::move(tile);
                    haveTile = true;
                }
            }
            rt.hasTerrain = haveTile;
            const auto meshIt = carriedMeshes.find(coord);
            if (meshIt != carriedMeshes.end()) {
                rt.terrainMesh = meshIt->second;
            }
            if (rt.terrainMesh == nullptr && haveTile && resources != nullptr) {
                rt.terrainMesh = Mesh::Create(MakeTerrainTileMeshData(rt.terrain));
            }
            if (Entity* terrain = scene->Find(rt.terrainEntity); terrain != nullptr) {
                if (MeshRenderer* renderer = terrain->Get<MeshRenderer>(); renderer != nullptr) {
                    // 整场重载后 ownedMesh 丢失、SceneTextureBinder 会回填整幅夹具网格；
                    // 这里恢复为流送 tile 网格（ownedMesh 优先于 primitive 缓存）。
                    renderer->primitive = MeshRenderer::Primitive::Terrain;
                    renderer->model = nullptr;
                    if (haveTile) {
                        ApplyTerrainRendererMaterial(*renderer, rt.terrain, resources, coord,
                                                     true);
                    }
                    renderer->ownedMesh = rt.terrainMesh;
                    renderer->mesh = rt.terrainMesh.get();
                }
            }
        }
        cells.emplace(coord, std::move(rt));
    }
    for (auto& [coord, mesh] : carriedMeshes) {
        if (roots.find(coord) == roots.end() && mesh != nullptr) {
            retiredMeshes.push_back(mesh);
        }
    }

    // 调度器同步：快照里存在的 cell → 直接置为 Mounted 并持有包；
    // 快照里已不存在的已加载 cell → 回落 Unloaded（pinned 时下一帧会重新加载）。
    for (const WorldCellEntry& entry : index.cells) {
        const CellCoord coord = entry.coord;
        const auto rootIt = roots.find(coord);
        const bool inScene = rootIt != roots.end() && !rootIt->second.rootId.IsNull();
        if (inScene) {
            CellPackage pkg;
            bool have = false;
            if (scheduler.StateOf(coord) == CellState::Mounted) {
                if (const CellPackage* cached = scheduler.PackageOf(coord); cached != nullptr) {
                    pkg = *cached;
                    have = true;
                }
            }
            if (!have) {
                const auto bytes = FileSystem::ReadBinary(JoinWorldPath(worldDir, entry.package));
                if (bytes.has_value()) {
                    have = CellPackage::Decode(*bytes, pkg);
                }
            }
            if (have) {
                scheduler.AdoptMounted(coord, std::move(pkg));
            } else {
                scheduler.ForceUnloaded(coord);
            }
        } else {
            const CellState state = scheduler.StateOf(coord);
            if (state == CellState::Mounted || state == CellState::Mounting ||
                state == CellState::Unloading || state == CellState::Decoded) {
                scheduler.ForceUnloaded(coord);
            }
        }
        scheduler.SetPinned(coord, dirty.contains(coord) || terrainDirty.contains(coord) ||
                                       selectionPins.contains(coord) || strokePins.contains(coord));
    }

    RebuildSnapshotsInternal();
    GS_LOG_INFO(
        "世界: 场景重建重挂完成（旧 {} cell → 认领 {} cell / {} 普通实体，脏 {} cell / 选中 pin {} cell）",
        oldCellCount, cells.size(), ordinary.size(), dirty.size(), selectionPins.size());
    if (sceneRebuiltHook) {
        sceneRebuiltHook();
    }
}

bool WorldHost::Save(std::string* error) {
    Impl& d = *m_Impl;
    const auto fail = [&d, error](std::string message) {
        GS_LOG_ERROR("世界保存失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    if (!d.open || d.scene == nullptr) {
        return fail("未打开世界");
    }
    d.scene->FlushPendingDestroy();
    // 先把尚未同步的编辑（如未经过 Revision 的改动）纳入脏表/快照。
    (void)SyncAfterEdit();

    Scene& scene = *d.scene;
    const TransformOwnerMap owners = BuildTransformOwners(scene);
    std::map<CellCoord, std::vector<EntityId>> groups;
    scene.ForEachEntity([&](Entity& entity) {
        if (IsInternalWorldEntity(entity) || entity.uid == 0) {
            return;
        }
        groups[DetermineEntityCell(entity, owners)].push_back(entity.id);
    });

    std::set<CellCoord> writeSet(d.dirty.begin(), d.dirty.end());
    writeSet.insert(d.terrainDirty.begin(), d.terrainDirty.end());
    std::unordered_set<CellCoord, CellCoordHash> newCells;
    bool indexChanged = false;
    for (const auto& [coord, ids] : groups) {
        (void)ids;
        if (d.index.Find(coord) == nullptr) {
            d.index.cells.push_back(MakeWorldCellEntry(coord, WorldIndex::DefaultPackagePath(coord)));
            newCells.insert(coord);
            writeSet.insert(coord);
            indexChanged = true;
        }
    }

    unsigned long long bytesWritten = 0;
    usize writtenCells = 0;
    usize terrainWritten = 0;
    for (const CellCoord& coord : writeSet) {
        const WorldCellEntry* entry = d.index.Find(coord);
        if (entry == nullptr) {
            continue; // 脏坐标既不在清单也无实体（例如已被清空的外围坐标）
        }
        CellPackage pkg;
        bool have = false;
        const bool isNewCell = newCells.contains(coord);
        if (d.scheduler.StateOf(coord) == CellState::Mounted) {
            if (const CellPackage* cached = d.scheduler.PackageOf(coord); cached != nullptr) {
                pkg = *cached;
                have = true;
            }
        }
        const std::string fullPath = JoinWorldPath(d.worldDir, entry->package);
        if (!have && !isNewCell) {
            const auto bytes = FileSystem::ReadBinary(fullPath);
            if (!bytes.has_value()) {
                return fail("读取 cell 包失败: " + fullPath + "（cell (" +
                            std::to_string(coord.x) + "," + std::to_string(coord.y) + ")）");
            }
            if (!CellPackage::Decode(*bytes, pkg)) {
                return fail("cell 包损坏: " + fullPath + "（cell (" + std::to_string(coord.x) +
                            "," + std::to_string(coord.y) + ")）");
            }
            have = true;
        }
        if (!have) {
            pkg.coord = coord;
            pkg.boundsMin = CellMinXZ(coord);
            pkg.boundsMax = CellMaxXZ(coord);
        }

        // 独立脏表：实体脏 → 仅替换 ENTITIES 段；地形脏 → 仅替换 TERRAIN 段；
        // 其他段原样保留（未涉及的段 payload 字节逐字节不变）。
        const bool entityDirtyCell = d.dirty.contains(coord) || isNewCell;
        const bool terrainDirtyCell = d.terrainDirty.contains(coord);
        const auto groupIt = groups.find(coord);
        const bool hasGroupEntities = groupIt != groups.end() && !groupIt->second.empty();
        // 跨 cell 拖拽途中经过的「中转 cell」会被标脏，但最终没有任何实体，包里原本也没有
        // ENTITIES 段 → 写入是空操作（逐字节不变），跳过以免磁盘/日志多出空重写。
        // 地形脏 cell 不能跳过（即使无 ENTITIES 段也要写 TERRAIN）。
        if (!terrainDirtyCell && !hasGroupEntities &&
            pkg.Find(CellSegmentType::Entities) == nullptr) {
            continue;
        }
        if (entityDirtyCell) {
            pkg.segments.erase(
                std::remove_if(pkg.segments.begin(), pkg.segments.end(),
                               [](const CellSegment& segment) {
                                   return segment.type == CellSegmentType::Entities;
                               }),
                pkg.segments.end());
            if (hasGroupEntities) {
                const std::string fragment =
                    SceneSerializer::SaveEntityFragment(scene, groupIt->second);
                pkg.SetSegment(CellSegmentType::Entities,
                               std::vector<u8>(fragment.begin(), fragment.end()));
            }
        }
        if (terrainDirtyCell) {
            const auto rtIt = d.cells.find(coord);
            if (rtIt == d.cells.end() || !rtIt->second.hasTerrain) {
                return fail("地形脏 cell (" + std::to_string(coord.x) + "," +
                            std::to_string(coord.y) + ") 缺少驻留地形数据");
            }
            std::vector<u8> terrainBytes = EncodeTerrainTile(rtIt->second.terrain);
            if (terrainBytes.empty()) {
                return fail("TERRAIN 段编码失败: cell (" + std::to_string(coord.x) + "," +
                            std::to_string(coord.y) + ")");
            }
            pkg.SetSegment(CellSegmentType::Terrain, std::move(terrainBytes));
            ++terrainWritten;
        }
        const std::vector<u8> encoded = pkg.Encode();
        if (encoded.empty()) {
            return fail("GSCP 包编码失败: cell (" + std::to_string(coord.x) + "," +
                        std::to_string(coord.y) + ")");
        }
        const std::string parentDir = ParentDirectory(fullPath);
        if (!parentDir.empty()) {
            (void)FileSystem::CreateDirectories(parentDir);
        }
        if (!FileSystem::WriteText(
                fullPath,
                std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size()))) {
            return fail("写入 cell 包失败: " + fullPath);
        }
        bytesWritten += encoded.size();
        ++writtenCells;
        // 已挂载 cell 的调度缓存包同步为新内容（不改变 Mounted 状态）。
        if (d.scheduler.StateOf(coord) == CellState::Mounted) {
            (void)d.scheduler.AdoptMounted(coord, std::move(pkg));
        }
    }

    if (indexChanged) {
        std::sort(d.index.cells.begin(), d.index.cells.end(),
                  [](const WorldCellEntry& a, const WorldCellEntry& b) {
                      return a.coord < b.coord;
                  });
        if (!d.index.Save(d.worldPath)) {
            return fail("写入世界清单失败: " + d.worldPath);
        }
    }

    d.dirty.clear();
    d.terrainDirty.clear();
    d.RefreshAllPins();
    d.RebuildSnapshotsInternal();
    const usize untouched =
        d.index.CellCount() > writtenCells ? d.index.CellCount() - writtenCells : 0;
    GS_LOG_INFO("世界已保存: {} | 重写 {} cell（{} 字节，新 cell {}，地形重写 {} cell），未改 {} cell",
                d.worldPath, writtenCells, bytesWritten, newCells.size(), terrainWritten, untouched);
    return true;
}

const StreamStats& WorldHost::Stats() const noexcept { return m_Impl->scheduler.Stats(); }

std::vector<WorldHost::MountedCell> WorldHost::MountedCells() const {
    std::vector<MountedCell> out;
    out.reserve(m_Impl->cells.size());
    for (const auto& [coord, rt] : m_Impl->cells) {
        MountedCell info;
        info.coord = coord;
        info.rootId = rt.rootId;
        info.entityCount = static_cast<u32>((rt.rootCreated ? 1u : 0u) +
                                            static_cast<u32>(rt.entities.size()) +
                                            (rt.terrainEntity.IsNull() ? 0u : 1u));
        out.push_back(info);
    }
    std::sort(out.begin(), out.end(), [](const MountedCell& a, const MountedCell& b) {
        return a.coord < b.coord;
    });
    return out;
}

usize WorldHost::MountedEntityCount() const noexcept {
    usize total = 0;
    for (const auto& [coord, rt] : m_Impl->cells) {
        (void)coord;
        total += (rt.rootCreated ? 1u : 0u) + rt.entities.size() +
                 (rt.terrainEntity.IsNull() ? 0u : 1u);
    }
    return total;
}

} // namespace gs
