#include "framework/Terrain/TerrainSystem.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/Log.h"
#include "foundation/ResourceManager.h"
#include "foundation/Terrain/TerrainCodec.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/Terrain/TerrainDataAsset.h"
#include "framework/Terrain/TerrainMaterialSync.h"
#include "framework/World/WorldHost.h"
#include "framework/physics/Collider3D.h"
#include "platform/FileSystem.h"
#include "render/Mesh.h"

namespace gs {
namespace {

TerrainStreamConfig SanitizeTerrainStreamConfig(TerrainStreamConfig config) noexcept {
    if (config.loadRadiusTiles < 0) {
        config.loadRadiusTiles = 0;
    }
    if (config.unloadRadiusTiles < config.loadRadiusTiles) {
        config.unloadRadiusTiles = config.loadRadiusTiles;
    }
    if (config.maxResidentTiles < 1) {
        config.maxResidentTiles = 1;
    }
    if (config.loadsPerFrame < 1) {
        config.loadsPerFrame = 1;
    }
    return config;
}

struct EntityIdHash {
    std::size_t operator()(const EntityId& id) const noexcept {
        return (static_cast<std::size_t>(id.index) << 32) ^
               static_cast<std::size_t>(id.generation);
    }
};

// 把地形碰撞体同步为全分辨率静态凹三角网格（legacy 与组件模式共用）。
void SyncTerrainCollider(Entity& entity, TerrainCollisionMesh mesh, int& synced) {
    Collider3D* collider = entity.Get<Collider3D>();
    if (collider == nullptr) {
        collider = &entity.Add<Collider3D>();
    } else if (collider->shape == ShapeType3D::ConcaveMesh && !collider->isTrigger &&
               collider->offset == glm::vec3{0.0f} &&
               collider->rotation == glm::quat{1.0f, 0.0f, 0.0f, 0.0f} &&
               collider->meshVertices == mesh.vertices &&
               collider->meshIndices == mesh.indices) {
        ++synced;
        return;
    }
    collider->shape = ShapeType3D::ConcaveMesh;
    collider->meshVertices = std::move(mesh.vertices);
    collider->meshIndices = std::move(mesh.indices);
    collider->offset = glm::vec3{0.0f, 0.0f, 0.0f};
    collider->rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    collider->isTrigger = false;
    ++synced;
}

// 射线-三角形求交（Möller–Trumbore，双面），与 TerrainEdit 的捡取口径一致。
bool RaySlab(float origin, float dir, float minV, float maxV, float& tMin, float& tMax) {
    if (std::fabs(dir) < 1.0e-9f) {
        return origin >= minV && origin <= maxV;
    }
    const float inv = 1.0f / dir;
    float t0 = (minV - origin) * inv;
    float t1 = (maxV - origin) * inv;
    if (t0 > t1) {
        std::swap(t0, t1);
    }
    tMin = std::max(tMin, t0);
    tMax = std::min(tMax, t1);
    return tMin <= tMax;
}

bool RayTriangle(const glm::vec3& origin, const glm::vec3& dir, const glm::vec3& a,
                 const glm::vec3& b, const glm::vec3& c, float& tOut) {
    const glm::vec3 edge1 = b - a;
    const glm::vec3 edge2 = c - a;
    const glm::vec3 p = glm::cross(dir, edge2);
    const float det = glm::dot(edge1, p);
    if (std::fabs(det) < 1.0e-12f) {
        return false;
    }
    const float invDet = 1.0f / det;
    const glm::vec3 tvec = origin - a;
    const float u = glm::dot(tvec, p) * invDet;
    if (u < 0.0f || u > 1.0f) {
        return false;
    }
    const glm::vec3 q = glm::cross(tvec, edge1);
    const float v = glm::dot(dir, q) * invDet;
    if (v < 0.0f || u + v > 1.0f) {
        return false;
    }
    const float t = glm::dot(edge2, q) * invDet;
    if (t <= 1.0e-6f) {
        return false;
    }
    tOut = t;
    return true;
}

} // namespace

struct TerrainSystem::Impl {
    enum class JobKind : u8 { LoadTile, BuildMesh };

    // ---- legacy（WorldHost 地形通道兼容模式）----
    struct TileState {
        int desiredLevel = 0;
        u32 desiredSkirtMask = 0;
        int appliedLevel = -1;
        u32 appliedSkirtMask = 0;
        float appliedSkirtDepth = 0.0f;
        u64 dataGeneration = 0;
        u64 appliedDataGeneration = 0;
        bool inFlight = false;
        u64 inFlightSeq = 0;
        std::size_t appliedVertices = kTerrainTileVertices;
        std::size_t appliedIndices = TerrainLodBaseIndexCount(0);
    };

    // ---- component（R2 组件模式）----
    struct TileKey {
        EntityId terrain{};
        CellCoord cell{};
        bool operator==(const TileKey& other) const noexcept {
            return terrain == other.terrain && cell == other.cell;
        }
    };
    struct TileKeyHash {
        std::size_t operator()(const TileKey& key) const noexcept {
            const std::size_t h1 = EntityIdHash{}(key.terrain);
            const std::size_t h2 = CellCoordHash{}(key.cell);
            return h1 ^ (h2 + 0x9E3779B97F4A7C15ull + (h1 << 6) + (h1 >> 2));
        }
    };
    struct ComponentTile {
        EntityId terrain{};
        CellCoord cell{};
        CellCoord worldCell{};
        CellCoord gridOffset{};
        int desiredLevel = 0;
        u32 desiredSkirtMask = 0;
        int appliedLevel = -1;
        u32 appliedSkirtMask = 0;
        float appliedSkirtDepth = 0.0f;
        u64 dataGeneration = 0;
        u64 appliedDataGeneration = 0;
        bool loaded = false;
        bool loading = false;
        bool loadFailed = false;
        u64 loadSeq = 0;
        bool inFlight = false;
        u64 inFlightSeq = 0;
        bool hasChunk = false;
        EntityId chunk{};
        std::size_t appliedVertices = 0;
        std::size_t appliedIndices = 0;
        u64 lastUsedFrame = 0;
        // R2 验收修复：材质同步只在 tile 数据代次变化时做（避免每帧 256 次字符串比较/分配）。
        u64 materialGeneration = 0;
        // 射线拾取 AABB 高度缓存（数据写脏后置 false，首次 Raycast 重算）。
        mutable bool boundsValid = false;
        mutable float boundsMinY = 0.0f;
        mutable float boundsMaxY = 0.0f;
    };
    struct Binding {
        EntityId entity{};
        std::string resolvedDir;
        std::shared_ptr<TerrainDataAsset> asset;
        CellCoord lastOffset{};
        CellCoord lastTileMin{0, 0};
        CellCoord lastTileMax{0, 0};
        glm::vec3 worldPos{0.0f, 0.0f, 0.0f};
    };

    struct Job {
        u64 seq = 0;
        JobKind kind = JobKind::BuildMesh;
        // legacy
        CellCoord cell{};
        u64 dataGeneration = 0;
        int lodLevel = 0;
        u32 skirtMask = 0;
        TerrainTileData tile;
        TerrainMeshOptions options;
        // component
        EntityId terrain{};
        CellCoord worldCell{};
        CellCoord gridOffset{};
        std::string assetDir;
    };

    struct Result {
        u64 seq = 0;
        JobKind kind = JobKind::BuildMesh;
        CellCoord cell{};
        u64 dataGeneration = 0;
        int lodLevel = 0;
        u32 skirtMask = 0;
        float skirtDepth = 0.0f;
        MeshData mesh;
        // component
        EntityId terrain{};
        CellCoord worldCell{};
        CellCoord gridOffset{};
        bool ok = true;
        TerrainTileData loadedTile;
    };

    WorldHost* host = nullptr;
    Scene* scene = nullptr;
    ResourceManager* resources = nullptr;
    TerrainLodConfig config{};
    bool running = false;
    bool legacy = false;
    bool needsUpdate = true;

    std::unordered_map<CellCoord, TileState, CellCoordHash> states;
    u64 nextGeneration = 1;
    u64 nextSeq = 1;
    u64 submittedRebuilds = 0;
    u64 completedRebuilds = 0;
    u64 staleDrops = 0;
    u64 loadedTileCounter = 0;
    u64 unloadedTileCounter = 0;
    TerrainSystem::TerrainStats stats;

    // component mode
    std::unordered_map<TileKey, ComponentTile, TileKeyHash> tiles;
    std::unordered_map<EntityId, Binding, EntityIdHash> bindings;
    std::unordered_map<std::string, std::shared_ptr<TerrainDataAsset>> assets;
    TerrainStreamConfig streamCfg{};
    bool streamingEnabled = true;
    EntityId activeTerrain{};
    std::vector<CellCoord> strokePins;
    u64 frameIndex = 0;
    // UpdateComponent 空闲快速路径：相机锚点/地形组件签名/脏标记都没变且无在途工作时跳过整帧扫描。
    bool hasLastAnchor = false;
    CellCoord lastAnchorWorld{};
    u64 lastComponentSignature = 0;
    // 本线程已入队销毁 chunk 实体但尚未 FlushPendingDestroy（编辑态不跑 Scene::Update，
    // 不兑现会让被删/被卸载的 chunk 多渲染若干帧）。
    bool chunkDestroyedSinceFlush = false;

    std::thread worker;
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::deque<Job> jobs;
    std::deque<Result> done;
    bool stop = false;

    void StartWorker() {
        stop = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            jobs.clear();
            done.clear();
        }
        worker = std::thread([this]() { WorkerLoop(); });
    }

    void StopWorker() {
        if (!worker.joinable()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
            jobs.clear();
        }
        cv.notify_all();
        worker.join();
        {
            std::lock_guard<std::mutex> lock(mutex);
            jobs.clear();
            done.clear();
            stop = false;
        }
    }

    void WorkerLoop() {
        std::unique_lock<std::mutex> lock(mutex);
        while (true) {
            cv.wait(lock, [this]() { return stop || !jobs.empty(); });
            if (stop) {
                return;
            }
            Job job = std::move(jobs.front());
            jobs.pop_front();
            lock.unlock();

            Result result;
            result.seq = job.seq;
            result.kind = job.kind;
            result.cell = job.cell;
            result.terrain = job.terrain;
            result.worldCell = job.worldCell;
            result.gridOffset = job.gridOffset;
            if (job.kind == JobKind::LoadTile) {
                const std::string path = TerrainDataAsset::TileBinPath(job.assetDir, job.cell);
                const auto bytes = FileSystem::ReadBinary(path);
                if (bytes.has_value()) {
                    TerrainTileData decoded;
                    if (DecodeTerrainTile(*bytes, decoded) && decoded.cell == job.cell) {
                        result.loadedTile = std::move(decoded);
                        result.ok = true;
                    } else {
                        result.ok = false;
                    }
                } else {
                    result.ok = false;
                }
            } else {
                result.dataGeneration = job.dataGeneration;
                result.lodLevel = job.lodLevel;
                result.skirtMask = job.skirtMask;
                result.skirtDepth = job.options.skirtDepth;
                result.mesh = BuildTerrainMesh(job.tile, job.options, job.gridOffset);
            }

            lock.lock();
            done.push_back(std::move(result));
        }
    }

    void ResetCounters() {
        nextGeneration = 1;
        nextSeq = 1;
        submittedRebuilds = 0;
        completedRebuilds = 0;
        staleDrops = 0;
        loadedTileCounter = 0;
        unloadedTileCounter = 0;
        stats = TerrainSystem::TerrainStats{};
        needsUpdate = true;
    }

    // ---- 组件模式辅助 ----
    Binding* FindBinding(EntityId entity) {
        const auto it = bindings.find(entity);
        return it == bindings.end() ? nullptr : &it->second;
    }

    // 按实体在场景中的 Terrain 组件解析/加载资产并补建绑定（不依赖本帧 Update 扫描）。
    // 撤销/重做在地形结构重载后、下一次 UpdateComponent 之前执行时也能直接写入资产。
    Binding* EnsureBinding(EntityId entity) {
        if (auto* existing = FindBinding(entity)) {
            return existing;
        }
        if (entity.IsNull() || scene == nullptr) {
            return nullptr;
        }
        Entity* owner = scene->Find(entity);
        if (owner == nullptr) {
            return nullptr;
        }
        Terrain* component = owner->Get<Terrain>();
        if (component == nullptr) {
            return nullptr;
        }
        const std::string dir = TerrainDataAsset::ResolveDir(component->assetPath);
        if (dir.empty()) {
            return nullptr;
        }
        Binding binding;
        binding.entity = entity;
        binding.resolvedDir = dir;
        binding.lastOffset = component->gridOffset;
        binding.lastTileMin = component->tileMin;
        binding.lastTileMax = component->tileMax;
        binding.worldPos = owner->transform.WorldPosition3D();
        auto ait = assets.find(dir);
        if (ait == assets.end()) {
            auto asset = std::make_shared<TerrainDataAsset>();
            std::string error;
            if (asset->Load(dir, &error)) {
                ait = assets.emplace(dir, std::move(asset)).first;
            } else {
                GS_LOG_ERROR("地形: 资产 '{}' 加载失败: {}", component->assetPath, error);
            }
        }
        if (ait != assets.end()) {
            binding.asset = ait->second;
        }
        needsUpdate = true; // 新绑定：下一帧 Update 需扫描生成 tile/chunk
        return &bindings.emplace(entity, std::move(binding)).first->second;
    }

    void DestroyChunk(ComponentTile& tile) {
        if (!tile.hasChunk) {
            return;
        }
        if (scene != nullptr) {
            Entity* entity = scene->Find(tile.chunk);
            if (entity != nullptr && entity->tag == "terrain_chunk") {
                scene->DestroyEntity(tile.chunk);
            }
        }
        chunkDestroyedSinceFlush = true;
        tile.hasChunk = false;
        tile.chunk = EntityId{};
    }

    // 立即兑现本系统入队的 chunk 销毁（场景存活时）。
    void FlushChunkDestroys() {
        if (chunkDestroyedSinceFlush && scene != nullptr) {
            scene->FlushPendingDestroy();
        }
        chunkDestroyedSinceFlush = false;
    }

    // legacy 兼容模式：按宿主当前驻留地形 cell 同步 states 表（移除出表、新增分配代次）。
    void SyncLegacyStateSet() {
        const std::vector<CellCoord> resident = host->TerrainCells();
        std::unordered_set<CellCoord, CellCoordHash> residentSet;
        residentSet.reserve(resident.size() * 2u + 1u);
        for (const CellCoord& coord : resident) {
            residentSet.insert(coord);
        }
        for (auto it = states.begin(); it != states.end();) {
            if (!residentSet.contains(it->first)) {
                it = states.erase(it);
            } else {
                ++it;
            }
        }
        for (const CellCoord& coord : resident) {
            const auto [it, inserted] = states.try_emplace(coord);
            if (inserted) {
                it->second.dataGeneration = nextGeneration++;
            }
        }
    }

    void EraseTerrainTiles(EntityId terrain, bool dropCache) {
        for (auto it = tiles.begin(); it != tiles.end();) {
            if (it->first.terrain == terrain) {
                DestroyChunk(it->second);
                if (dropCache) {
                    if (Binding* binding = FindBinding(terrain); binding != nullptr &&
                                                                binding->asset != nullptr) {
                        binding->asset->DropCachedTile(it->first.cell);
                    }
                }
                it = tiles.erase(it);
            } else {
                ++it;
            }
        }
    }

    // 组件 tileMin/tileMax 缩小后：清掉该地形落在组件矩形之外的驻留 tile/chunk
    // （资产数据不删——再次扩大时无需重建高度）。
    void EraseTerrainTilesOutside(EntityId terrain, const CellCoord& min, const CellCoord& max) {
        for (auto it = tiles.begin(); it != tiles.end();) {
            if (it->first.terrain == terrain &&
                (it->first.cell.x < min.x || it->first.cell.x > max.x ||
                 it->first.cell.y < min.y || it->first.cell.y > max.y)) {
                DestroyChunk(it->second);
                it = tiles.erase(it);
            } else {
                ++it;
            }
        }
    }

    // 兜底创建/认领 chunk 内部实体并同步材质（reloadNull=true 时重新尝试加载空贴图）。
    void EnsureChunk(ComponentTile& tile, const TerrainTileData& data, bool reloadNull) {
        if (scene == nullptr) {
            return;
        }
        Entity* terrainEntity = scene->Find(tile.terrain);
        if (terrainEntity == nullptr || terrainEntity->Get<Terrain>() == nullptr) {
            return;
        }
        Entity* chunk = tile.hasChunk ? scene->Find(tile.chunk) : nullptr;
        if (chunk == nullptr || chunk->tag != "terrain_chunk") {
            chunk = &scene->CreateEntity(
                "terrain_chunk_" + std::to_string(tile.worldCell.x) + "_" +
                    std::to_string(tile.worldCell.y),
                "terrain_chunk");
            chunk->uid = 0;
            chunk->transform.SetParent(&terrainEntity->transform);
            // 网格顶点是世界坐标（含 gridOffset）→ 抵消地形实体位移，chunk 世界矩阵恒等。
            chunk->transform.SetLocalPosition(-terrainEntity->transform.WorldPosition3D());
            MeshRenderer& renderer = chunk->Add<MeshRenderer>();
            renderer.size = glm::vec3{1.0f, 1.0f, 1.0f};
            tile.chunk = chunk->id;
            tile.hasChunk = true;
            tile.appliedLevel = -1; // 新实体需重建网格
            reloadNull = true;
            if (MeshRenderer* r = chunk->Get<MeshRenderer>()) {
                ApplyTerrainRendererMaterial(*r, data, resources, tile.worldCell, reloadNull);
            }
            tile.materialGeneration = tile.dataGeneration;
            return;
        }
        chunk->transform.SetLocalPosition(-terrainEntity->transform.WorldPosition3D());
        if (MeshRenderer* r = chunk->Get<MeshRenderer>()) {
            ApplyTerrainRendererMaterial(*r, data, resources, tile.worldCell, reloadNull);
        }
        tile.materialGeneration = tile.dataGeneration;
    }

    // 跨 tile 连续法线：取相邻 tile 越过共享边界向内的采样（按 LOD stride 1/2/4 各一组）。
    // 边界顶点本身两侧高度相同，必须用两侧内点做中心差分才连续（详见 TerrainEdgeHeights）。
    // 邻居文件不在缓存时 Tile() 会懒读（缓存命中后无 IO），流送模式下先建好的 tile 也能拿到正确法线。
    TerrainEdgeHeights GatherEdgeHeights(TerrainDataAsset& asset, const CellCoord& cell) {
        using LodGrid = std::array<std::array<float, kTerrainTileGrid>, kTerrainEdgeLodLevels>;
        TerrainEdgeHeights edges;
        const auto gatherColumn = [&asset](const CellCoord& neighbor, bool fromRightBoundary,
                                           LodGrid& out) {
            if (!asset.IsInRange(neighbor)) {
                return false;
            }
            const TerrainTileData* tile = asset.Tile(neighbor);
            if (tile == nullptr) {
                return false;
            }
            for (int lod = 0; lod < kTerrainEdgeLodLevels; ++lod) {
                const int stride = 1 << lod;
                const int col = fromRightBoundary ? (kTerrainCellQuads - stride) : stride;
                for (int r = 0; r < kTerrainTileGrid; ++r) {
                    out[static_cast<std::size_t>(lod)][static_cast<std::size_t>(r)] =
                        tile->heights[static_cast<std::size_t>(r) * kTerrainTileGrid +
                                      static_cast<std::size_t>(col)];
                }
            }
            return true;
        };
        const auto gatherRow = [&asset](const CellCoord& neighbor, bool fromBottomBoundary,
                                        LodGrid& out) {
            if (!asset.IsInRange(neighbor)) {
                return false;
            }
            const TerrainTileData* tile = asset.Tile(neighbor);
            if (tile == nullptr) {
                return false;
            }
            for (int lod = 0; lod < kTerrainEdgeLodLevels; ++lod) {
                const int stride = 1 << lod;
                const int row = fromBottomBoundary ? (kTerrainCellQuads - stride) : stride;
                for (int c = 0; c < kTerrainTileGrid; ++c) {
                    out[static_cast<std::size_t>(lod)][static_cast<std::size_t>(c)] =
                        tile->heights[static_cast<std::size_t>(row) * kTerrainTileGrid +
                                      static_cast<std::size_t>(c)];
                }
            }
            return true;
        };
        // 左邻（cell.x-1）的右边界为共享边界，向内 ←X（col 16-stride）；
        // 右邻（cell.x+1）的左边界为共享边界，向内 +X（col stride）；
        // 上邻（cell.y-1）的下边界为共享边界，向内 ←Z（row 16-stride）；
        // 下邻（cell.y+1）的上边界为共享边界，向内 +Z（row stride）。
        edges.hasLeft = gatherColumn(CellCoord{cell.x - 1, cell.y}, true, edges.left);
        edges.hasRight = gatherColumn(CellCoord{cell.x + 1, cell.y}, false, edges.right);
        edges.hasTop = gatherRow(CellCoord{cell.x, cell.y - 1}, true, edges.top);
        edges.hasBottom = gatherRow(CellCoord{cell.x, cell.y + 1}, false, edges.bottom);
        return edges;
    }

    void RefreshComponentStats(const CellCoord& anchor) {
        TerrainSystem::TerrainStats next;
        next.anchorCell = anchor;
        next.terrainCount = static_cast<int>(bindings.size());
        next.submittedRebuilds = static_cast<std::size_t>(submittedRebuilds);
        next.completedRebuilds = static_cast<std::size_t>(completedRebuilds);
        next.staleDrops = static_cast<std::size_t>(staleDrops);
        next.loadedTiles = static_cast<std::size_t>(loadedTileCounter);
        next.unloadedTiles = static_cast<std::size_t>(unloadedTileCounter);
        for (const auto& [id, binding] : bindings) {
            if (binding.asset == nullptr) {
                continue;
            }
            const TerrainAssetMeta& meta = binding.asset->Meta();
            if (const Entity* entity = scene != nullptr ? scene->Find(id) : nullptr;
                entity != nullptr) {
                if (const Terrain* component = entity->Get<Terrain>()) {
                    const int minX = std::max(component->tileMin.x, meta.tileMin.x);
                    const int maxX = std::min(component->tileMax.x, meta.tileMax.x);
                    const int minY = std::max(component->tileMin.y, meta.tileMin.y);
                    const int maxY = std::min(component->tileMax.y, meta.tileMax.y);
                    if (minX <= maxX && minY <= maxY) {
                        next.totalTiles += (maxX - minX + 1) * (maxY - minY + 1);
                    }
                }
            }
        }
        for (const auto& [key, tile] : tiles) {
            if (tile.loaded) {
                ++next.residentTiles;
                const int level = tile.appliedLevel >= 0 ? tile.appliedLevel : 0;
                if (level >= 0 && level < kTerrainLodLevelCount) {
                    ++next.lodCounts[static_cast<std::size_t>(level)];
                }
                next.totalVertices += tile.appliedVertices;
                next.totalIndices += tile.appliedIndices;
                ++next.ringTileCounts[CellRingDistance(tile.worldCell, anchor)];
            }
            if (tile.loading) {
                ++next.pendingLoads;
            }
            if (tile.inFlight) {
                ++next.inFlightRebuilds;
            }
            if (tile.loaded && (tile.inFlight || tile.appliedLevel != tile.desiredLevel ||
                                tile.appliedSkirtMask != tile.desiredSkirtMask ||
                                tile.appliedDataGeneration != tile.dataGeneration ||
                                (tile.desiredSkirtMask != 0u &&
                                 tile.appliedSkirtDepth != config.skirtDepth))) {
                ++next.pendingRebuilds;
            }
        }
        stats = std::move(next);
    }

    bool ApplyComponentMesh(ComponentTile& tile, const Result& result) {
        if (scene == nullptr) {
            return false;
        }
        Entity* chunk = tile.hasChunk ? scene->Find(tile.chunk) : nullptr;
        if (chunk == nullptr) {
            return false;
        }
        MeshRenderer* renderer = chunk->Get<MeshRenderer>();
        if (renderer == nullptr) {
            return false;
        }
        if (resources == nullptr) {
            return true; // 无头模式不创建 GPU 网格，校验通过即成功
        }
        std::shared_ptr<Mesh> newMesh = Mesh::Create(result.mesh);
        if (newMesh == nullptr) {
            GS_LOG_ERROR("地形: chunk ({},{}) LOD 网格替换失败", result.worldCell.x,
                         result.worldCell.y);
            return false;
        }
        renderer->ownedMesh = std::move(newMesh);
        renderer->mesh = renderer->ownedMesh.get();
        return true;
    }

    // ---- legacy 统计 ----
    void RefreshLegacyStats(const CellCoord& anchor) {
        TerrainSystem::TerrainStats next;
        next.anchorCell = anchor;
        next.residentTiles = static_cast<int>(states.size());
        next.totalTiles = static_cast<int>(states.size());
        next.terrainCount = static_cast<int>(states.size());
        next.submittedRebuilds = static_cast<std::size_t>(submittedRebuilds);
        next.completedRebuilds = static_cast<std::size_t>(completedRebuilds);
        next.staleDrops = static_cast<std::size_t>(staleDrops);
        for (const auto& [coord, state] : states) {
            const int level = state.appliedLevel >= 0 ? state.appliedLevel : 0;
            if (level >= 0 && level < kTerrainLodLevelCount) {
                ++next.lodCounts[static_cast<std::size_t>(level)];
            }
            next.totalVertices += state.appliedVertices;
            next.totalIndices += state.appliedIndices;
            if (state.inFlight) {
                ++next.inFlightRebuilds;
            }
            if (state.inFlight || state.appliedLevel != state.desiredLevel ||
                state.appliedSkirtMask != state.desiredSkirtMask ||
                state.appliedDataGeneration != state.dataGeneration ||
                (state.desiredSkirtMask != 0u && state.appliedSkirtDepth != config.skirtDepth)) {
                ++next.pendingRebuilds;
            }
            ++next.ringTileCounts[CellRingDistance(coord, anchor)];
        }
        stats = std::move(next);
    }

    void UpdateComponent(TerrainSystem* self, const glm::vec3& cameraPos);
    void UpdateLegacy(float dt, const glm::vec3& cameraPos);
};

// ---------------------------------------------------------------------------
// legacy 模式（WorldHost 地形通道）：R2 前实现原样保留，保证旧 selftest 与
// 旧世界路径逐位一致。
// ---------------------------------------------------------------------------

void TerrainSystem::Impl::UpdateLegacy(float /*dt*/, const glm::vec3& cameraPos) {
    TerrainSystem::Impl& d = *this;
    if (!d.running || d.host == nullptr) {
        return;
    }
    d.config = SanitizeTerrainLodConfig(d.config);
    const TerrainLodConfig& cfg = d.config;
    const CellCoord anchor = WorldToCell(cameraPos);
    d.SyncLegacyStateSet();
    for (auto& [coord, state] : d.states) {
        state.desiredLevel = TerrainLodForCell(coord, anchor, cfg);
    }
    if (cfg.includeSkirt) {
        static constexpr int kSideDx[4] = {0, 0, -1, 1};
        static constexpr int kSideDy[4] = {-1, 1, 0, 0};
        for (auto& [coord, state] : d.states) {
            u32 mask = 0;
            for (int side = 0; side < 4; ++side) {
                const CellCoord neighbor{coord.x + kSideDx[side], coord.y + kSideDy[side]};
                const auto it = d.states.find(neighbor);
                // 只在「本级比邻居更粗」的一侧生成裙边：共享边界处只保留粗方一堵墙，
                // 避免双方都生成裙边导致共面重叠（overdraw / 背面 z-fighting 亮线，
                // 且随视角 LOD 重排跑动）。level 数值越大 = 网格越粗。
                if (it != d.states.end() && state.desiredLevel > it->second.desiredLevel) {
                    mask |= (1u << side);
                }
            }
            state.desiredSkirtMask = mask;
        }
    } else {
        for (auto& [coord, state] : d.states) {
            state.desiredSkirtMask = 0u;
        }
    }

    int uploadsThisFrame = 0;
    while (true) {
        Impl::Result result;
        bool have = false;
        {
            std::lock_guard<std::mutex> lock(d.mutex);
            if (!d.done.empty()) {
                result = std::move(d.done.front());
                d.done.pop_front();
                have = true;
            }
        }
        if (!have) {
            break;
        }
        if (result.kind != Impl::JobKind::BuildMesh) {
            continue;
        }
        const auto stateIt = d.states.find(result.cell);
        if (stateIt == d.states.end()) {
            ++d.staleDrops;
            continue;
        }
        Impl::TileState& state = stateIt->second;
        const bool stale = !state.inFlight || result.seq != state.inFlightSeq ||
                           result.dataGeneration != state.dataGeneration ||
                           result.lodLevel != state.desiredLevel ||
                           result.skirtMask != state.desiredSkirtMask ||
                           (result.skirtMask != 0u && result.skirtDepth != cfg.skirtDepth);
        if (stale) {
            if (state.inFlightSeq == result.seq) {
                state.inFlight = false;
                state.inFlightSeq = 0;
            }
            ++d.staleDrops;
            continue;
        }
        if (uploadsThisFrame >= cfg.maxUploadsPerFrame) {
            std::lock_guard<std::mutex> lock(d.mutex);
            d.done.push_front(std::move(result));
            break;
        }
        const bool applied = d.host->ReplaceTerrainMesh(result.cell, result.mesh);
        state.inFlight = false;
        state.inFlightSeq = 0;
        ++uploadsThisFrame;
        if (applied) {
            state.appliedLevel = result.lodLevel;
            state.appliedSkirtMask = result.skirtMask;
            state.appliedSkirtDepth = result.skirtDepth;
            state.appliedDataGeneration = result.dataGeneration;
            state.appliedVertices = result.mesh.vertices.size();
            state.appliedIndices = result.mesh.indices.size();
            ++d.completedRebuilds;
        }
    }

    std::vector<Impl::Job> toSubmit;
    for (auto& [coord, state] : d.states) {
        if (state.inFlight) {
            continue;
        }
        if (state.appliedLevel == state.desiredLevel &&
            state.appliedSkirtMask == state.desiredSkirtMask &&
            state.appliedDataGeneration == state.dataGeneration &&
            (state.desiredSkirtMask == 0u || state.appliedSkirtDepth == cfg.skirtDepth)) {
            continue;
        }
        const TerrainTileData* tile = d.host->TerrainOf(coord);
        if (tile == nullptr) {
            continue;
        }
        Impl::Job job;
        job.seq = d.nextSeq++;
        job.kind = Impl::JobKind::BuildMesh;
        job.cell = coord;
        job.dataGeneration = state.dataGeneration;
        job.lodLevel = state.desiredLevel;
        job.skirtMask = state.desiredSkirtMask;
        job.tile = *tile;
        job.options.lodLevel = state.desiredLevel;
        job.options.includeSkirt = cfg.includeSkirt && state.desiredSkirtMask != 0u;
        job.options.skirtSides = state.desiredSkirtMask;
        job.options.skirtDepth = cfg.skirtDepth;
        state.inFlight = true;
        state.inFlightSeq = job.seq;
        ++d.submittedRebuilds;
        toSubmit.push_back(std::move(job));
    }
    if (!toSubmit.empty()) {
        {
            std::lock_guard<std::mutex> lock(d.mutex);
            for (Impl::Job& job : toSubmit) {
                d.jobs.push_back(std::move(job));
            }
        }
        d.cv.notify_one();
    }

    d.RefreshLegacyStats(anchor);
    d.needsUpdate = false;
}

// ---------------------------------------------------------------------------
// component 模式（R2）：扫描场景 Terrain 组件 → tile 驻留调度 → chunk 实体 → LOD 网格
// ---------------------------------------------------------------------------

void TerrainSystem::Impl::UpdateComponent(TerrainSystem* self, const glm::vec3& cameraPos) {
    Impl& d = *this;
    d.config = SanitizeTerrainLodConfig(d.config);
    d.streamCfg = SanitizeTerrainStreamConfig(d.streamCfg);
    ++d.frameIndex;

    // ① 扫描场景 Terrain 组件，同步 bindings（组件字段签名用于空闲帧判定）
    std::vector<std::pair<EntityId, Terrain*>> comps;
    u64 signature = 1469598103934665603ull;
    const auto mix = [&signature](u64 value) {
        signature ^= value;
        signature *= 1099511628211ull;
    };
    d.scene->ForEach<Terrain>([&](Entity& entity, Terrain& component) {
        comps.emplace_back(entity.id, &component);
        component.BindRuntime(self, entity.id);
        mix(static_cast<u64>(entity.id.index));
        mix(static_cast<u64>(entity.id.generation));
        for (const char ch : component.assetPath) {
            mix(static_cast<u64>(static_cast<unsigned char>(ch)));
        }
        mix(static_cast<u64>(static_cast<u32>(component.tileMin.x)));
        mix(static_cast<u64>(static_cast<u32>(component.tileMax.x)));
        mix(static_cast<u64>(static_cast<u32>(component.tileMin.y)));
        mix(static_cast<u64>(static_cast<u32>(component.tileMax.y)));
        mix(static_cast<u64>(static_cast<u32>(component.gridOffset.x)));
        mix(static_cast<u64>(static_cast<u32>(component.gridOffset.y)));
    });
    bool bindingsChanged = false;
    for (auto it = d.bindings.begin(); it != d.bindings.end();) {
        bool present = false;
        for (const auto& entry : comps) {
            if (entry.first == it->first) {
                present = true;
                break;
            }
        }
        if (!present) {
            d.EraseTerrainTiles(it->first, false);
            it = d.bindings.erase(it);
            bindingsChanged = true;
        } else {
            ++it;
        }
    }
    for (auto& [id, component] : comps) {
        const std::string dir = TerrainDataAsset::ResolveDir(component->assetPath);
        auto bit = d.bindings.find(id);
        if (bit == d.bindings.end() || bit->second.resolvedDir != dir) {
            if (bit != d.bindings.end()) {
                d.EraseTerrainTiles(id, false);
                d.bindings.erase(bit);
            }
            Binding binding;
            binding.entity = id;
            binding.resolvedDir = dir;
            binding.lastOffset = component->gridOffset;
            binding.lastTileMin = component->tileMin;
            binding.lastTileMax = component->tileMax;
            if (!dir.empty()) {
                auto ait = d.assets.find(dir);
                if (ait == d.assets.end()) {
                    auto asset = std::make_shared<TerrainDataAsset>();
                    std::string error;
                    if (asset->Load(dir, &error)) {
                        ait = d.assets.emplace(dir, std::move(asset)).first;
                    } else {
                        GS_LOG_ERROR("地形: 资产 '{}' 加载失败: {}", component->assetPath, error);
                    }
                }
                if (ait != d.assets.end()) {
                    binding.asset = ait->second;
                }
            }
            bit = d.bindings.emplace(id, std::move(binding)).first;
            bindingsChanged = true;
            d.needsUpdate = true;
        }
        if (bit->second.lastOffset != component->gridOffset) {
            d.EraseTerrainTiles(id, false);
            bit->second.lastOffset = component->gridOffset;
            bindingsChanged = true;
            d.needsUpdate = true;
        }
        // 检视面板改 tileMin/tileMax（扩/缩范围）：扩容先补资产（新 tile 填平 0 并标脏，
        // 随 SaveDirtyAssets 写盘），再清掉组件矩形之外的驻留 tile/chunk，立即生效。
        if (bit->second.lastTileMin.x != component->tileMin.x ||
            bit->second.lastTileMin.y != component->tileMin.y ||
            bit->second.lastTileMax.x != component->tileMax.x ||
            bit->second.lastTileMax.y != component->tileMax.y) {
            if (bit->second.asset != nullptr && component->tileMin.x <= component->tileMax.x &&
                component->tileMin.y <= component->tileMax.y) {
                const TerrainAssetMeta& meta = bit->second.asset->Meta();
                if (component->tileMin.x < meta.tileMin.x ||
                    component->tileMin.y < meta.tileMin.y ||
                    component->tileMax.x > meta.tileMax.x ||
                    component->tileMax.y > meta.tileMax.y) {
                    if (bit->second.asset->EnsureRange(component->tileMin, component->tileMax,
                                                       0.0f)) {
                        GS_LOG_INFO(
                            "地形: 组件范围扩大 '{}' 资产扩至 [{},{}]..[{},{}]（新增 tile 填平 "
                            "0，保存场景时写盘）",
                            component->assetPath, component->tileMin.x, component->tileMin.y,
                            component->tileMax.x, component->tileMax.y);
                    } else {
                        GS_LOG_WARN(
                            "地形: 组件范围扩大失败 '{}' [{},{}]..[{},{}]（超单轴上限 {} tile？"
                            "资产范围保持不变）",
                            component->assetPath, component->tileMin.x, component->tileMin.y,
                            component->tileMax.x, component->tileMax.y, kTerrainMaxTilesPerAxis);
                    }
                }
            }
            d.EraseTerrainTilesOutside(id, component->tileMin, component->tileMax);
            bit->second.lastTileMin = component->tileMin;
            bit->second.lastTileMax = component->tileMax;
            bindingsChanged = true;
            d.needsUpdate = true;
        }
        if (Entity* owner = d.scene->Find(id); owner != nullptr) {
            bit->second.worldPos = owner->transform.WorldPosition3D();
        }
    }
    if (bindingsChanged) {
        // chunk 子实体已入队销毁：立即兑现，避免被删地形/重绑定的 chunk 多渲染一帧。
        d.FlushChunkDestroys();
    }

    const CellCoord anchorWorld = WorldToCell(cameraPos);

    // 空闲快速路径：组件/锚点/脏标记都没变且无在途工作时，跳过 ②–⑦ 的全量扫描与材质同步。
    if (!d.needsUpdate && d.hasLastAnchor && anchorWorld == d.lastAnchorWorld &&
        signature == d.lastComponentSignature) {
        bool pending = false;
        {
            std::lock_guard<std::mutex> lock(d.mutex);
            pending = !d.done.empty() || !d.jobs.empty();
        }
        if (!pending) {
            for (const auto& [key, st] : d.tiles) {
                if (!st.loaded || st.inFlight || st.loading ||
                    st.appliedLevel != st.desiredLevel ||
                    st.appliedSkirtMask != st.desiredSkirtMask ||
                    st.appliedDataGeneration != st.dataGeneration) {
                    pending = true;
                    break;
                }
            }
        }
        if (!pending) {
            return;
        }
    }

    // ② 期望 tile 集：流送关 = 组件矩形 ∩ 资产范围全量；流送开 = 锚点环内（环近者优先占容量）
    struct Candidate {
        int ring = 0;
        CellCoord cell{};
        CellCoord worldCell{};
        CellCoord gridOffset{};
        EntityId terrain{};
    };
    std::vector<Candidate> candidates;
    for (auto& [id, component] : comps) {
        Binding* binding = d.FindBinding(id);
        if (binding == nullptr || binding->asset == nullptr) {
            continue;
        }
        const TerrainAssetMeta& meta = binding->asset->Meta();
        const int minX = std::max(component->tileMin.x, meta.tileMin.x);
        const int maxX = std::min(component->tileMax.x, meta.tileMax.x);
        const int minY = std::max(component->tileMin.y, meta.tileMin.y);
        const int maxY = std::min(component->tileMax.y, meta.tileMax.y);
        for (int cy = minY; cy <= maxY; ++cy) {
            for (int cx = minX; cx <= maxX; ++cx) {
                const CellCoord cell{cx, cy};
                const CellCoord worldCell = OffsetCell(cell, component->gridOffset);
                const int ring = CellRingDistance(worldCell, anchorWorld);
                if (d.streamingEnabled && ring > d.streamCfg.loadRadiusTiles) {
                    // 已驻留（卸载滞后环内）仍保活，只是不作为新目标
                    const auto it = d.tiles.find(Impl::TileKey{id, cell});
                    if (it != d.tiles.end()) {
                        it->second.lastUsedFrame = d.frameIndex;
                    }
                    continue;
                }
                candidates.push_back(Candidate{ring, cell, worldCell, component->gridOffset, id});
            }
        }
    }
    if (d.streamingEnabled) {
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& a, const Candidate& b) {
                      if (a.ring != b.ring) {
                          return a.ring < b.ring;
                      }
                      if (a.cell.y != b.cell.y) {
                          return a.cell.y < b.cell.y;
                      }
                      return a.cell.x < b.cell.x;
                  });
    }
    for (const Candidate& candidate : candidates) {
        const Impl::TileKey key{candidate.terrain, candidate.cell};
        auto it = d.tiles.find(key);
        if (it == d.tiles.end()) {
            // 流送开且已达驻留上限：更远的期望 tile 暂不驻留（等旧 tile 出环卸载后再装）
            if (d.streamingEnabled &&
                static_cast<int>(d.tiles.size()) >= d.streamCfg.maxResidentTiles) {
                continue;
            }
            it = d.tiles.emplace(key, ComponentTile{}).first;
            ComponentTile& st = it->second;
            st.terrain = candidate.terrain;
            st.cell = candidate.cell;
            st.worldCell = candidate.worldCell;
            st.gridOffset = candidate.gridOffset;
            st.dataGeneration = d.nextGeneration++;
        } else if (it->second.gridOffset != candidate.gridOffset ||
                   it->second.worldCell != candidate.worldCell) {
            d.DestroyChunk(it->second);
            it->second.worldCell = candidate.worldCell;
            it->second.gridOffset = candidate.gridOffset;
            it->second.dataGeneration = d.nextGeneration++;
            it->second.appliedLevel = -1;
        }
        it->second.lastUsedFrame = d.frameIndex;
    }

    // ③ 流送开：超卸载环 / LRU 上限的 tile 卸载（脏/正在重建/pin 不卸）
    if (d.streamingEnabled) {
        const auto pinned = [&d](const ComponentTile& st) {
            if (st.inFlight) {
                return true;
            }
            for (const CellCoord& pin : d.strokePins) {
                if (pin == st.cell || pin == st.worldCell) {
                    return true;
                }
            }
            if (Binding* binding = d.FindBinding(st.terrain); binding != nullptr &&
                                                              binding->asset != nullptr &&
                                                              binding->asset->IsTileDirty(st.cell)) {
                return true;
            }
            return false;
        };
        for (auto it = d.tiles.begin(); it != d.tiles.end();) {
            ComponentTile& st = it->second;
            const int ring = CellRingDistance(st.worldCell, anchorWorld);
            if (ring > d.streamCfg.unloadRadiusTiles && !pinned(st)) {
                d.DestroyChunk(st);
                if (Binding* binding = d.FindBinding(st.terrain);
                    binding != nullptr && binding->asset != nullptr) {
                    binding->asset->DropCachedTile(st.cell);
                }
                ++d.unloadedTileCounter;
                it = d.tiles.erase(it);
            } else {
                ++it;
            }
        }
        const int cap = d.streamCfg.maxResidentTiles;
        while (static_cast<int>(d.tiles.size()) > cap) {
            auto victim = d.tiles.end();
            // 优先淘汰已出锚点环的旧 tile；不够再从环内按 LRU 淘汰
            for (int pass = 0; pass < 2 && victim == d.tiles.end(); ++pass) {
                for (auto it = d.tiles.begin(); it != d.tiles.end(); ++it) {
                    const ComponentTile& st = it->second;
                    if (pinned(st)) {
                        continue;
                    }
                    if (pass == 0 && CellRingDistance(st.worldCell, anchorWorld) <=
                                        d.streamCfg.loadRadiusTiles) {
                        continue;
                    }
                    if (victim == d.tiles.end() ||
                        st.lastUsedFrame < victim->second.lastUsedFrame) {
                        victim = it;
                    }
                }
            }
            if (victim == d.tiles.end()) {
                break;
            }
            d.DestroyChunk(victim->second);
            if (Binding* binding = d.FindBinding(victim->second.terrain);
                binding != nullptr && binding->asset != nullptr) {
                binding->asset->DropCachedTile(victim->first.cell);
            }
            ++d.unloadedTileCounter;
            d.tiles.erase(victim);
        }
    }

    // ④ 数据装载：流送关同步一次装齐；流送开交后台 IO（预算内收割）
    std::vector<Impl::Job> loadJobs;
    for (auto& [key, st] : d.tiles) {
        if (st.loaded || st.loading || st.loadFailed) {
            continue;
        }
        Binding* binding = d.FindBinding(st.terrain);
        if (binding == nullptr || binding->asset == nullptr) {
            st.loadFailed = true;
            continue;
        }
        if (!d.streamingEnabled) {
            const TerrainTileData* tile = binding->asset->Tile(st.cell);
            if (tile != nullptr) {
                st.loaded = true;
                ++d.loadedTileCounter;
            } else {
                st.loadFailed = true;
            }
            continue;
        }
        Impl::Job job;
        job.seq = d.nextSeq++;
        job.kind = Impl::JobKind::LoadTile;
        job.terrain = st.terrain;
        job.cell = st.cell;
        job.worldCell = st.worldCell;
        job.assetDir = binding->resolvedDir;
        st.loading = true;
        st.loadSeq = job.seq;
        loadJobs.push_back(std::move(job));
    }
    if (!loadJobs.empty()) {
        {
            std::lock_guard<std::mutex> lock(d.mutex);
            for (Impl::Job& job : loadJobs) {
                d.jobs.push_back(std::move(job));
            }
        }
        d.cv.notify_one();
    }

    // ⑤ 收割后台结果（装载 + 网格）：过期丢弃，有效结果受每帧预算约束
    int uploads = 0;
    int installs = 0;
    while (true) {
        Impl::Result result;
        bool have = false;
        {
            std::lock_guard<std::mutex> lock(d.mutex);
            if (!d.done.empty()) {
                result = std::move(d.done.front());
                d.done.pop_front();
                have = true;
            }
        }
        if (!have) {
            break;
        }
        if (result.kind == Impl::JobKind::LoadTile) {
            const Impl::TileKey key{result.terrain, result.cell};
            auto it = d.tiles.find(key);
            if (it == d.tiles.end() || !it->second.loading ||
                it->second.loadSeq != result.seq) {
                ++d.staleDrops;
                continue;
            }
            ComponentTile& st = it->second;
            if (!result.ok) {
                st.loading = false;
                st.loadFailed = true;
                continue;
            }
            if (installs >= d.streamCfg.loadsPerFrame) {
                std::lock_guard<std::mutex> lock(d.mutex);
                d.done.push_front(std::move(result));
                break;
            }
            st.loading = false;
            Binding* binding = d.FindBinding(st.terrain);
            if (binding == nullptr || binding->asset == nullptr ||
                !binding->asset->InstallLoadedTile(st.cell, std::move(result.loadedTile))) {
                st.loadFailed = true;
                continue;
            }
            st.loaded = true;
            ++installs;
            ++d.loadedTileCounter;
            continue;
        }
        const Impl::TileKey key{result.terrain, result.cell};
        auto it = d.tiles.find(key);
        if (it == d.tiles.end()) {
            ++d.staleDrops;
            continue;
        }
        ComponentTile& st = it->second;
        const bool stale = !st.inFlight || result.seq != st.inFlightSeq ||
                           result.dataGeneration != st.dataGeneration ||
                           result.lodLevel != st.desiredLevel ||
                           result.skirtMask != st.desiredSkirtMask ||
                           (result.skirtMask != 0u && result.skirtDepth != d.config.skirtDepth);
        if (stale) {
            if (st.inFlightSeq == result.seq) {
                st.inFlight = false;
                st.inFlightSeq = 0;
            }
            ++d.staleDrops;
            continue;
        }
        if (uploads >= d.config.maxUploadsPerFrame) {
            std::lock_guard<std::mutex> lock(d.mutex);
            d.done.push_front(std::move(result));
            break;
        }
        const bool applied = d.ApplyComponentMesh(st, result);
        st.inFlight = false;
        st.inFlightSeq = 0;
        ++uploads;
        if (applied) {
            st.appliedLevel = result.lodLevel;
            st.appliedSkirtMask = result.skirtMask;
            st.appliedSkirtDepth = result.skirtDepth;
            st.appliedDataGeneration = result.dataGeneration;
            st.appliedVertices = result.mesh.vertices.size();
            st.appliedIndices = result.mesh.indices.size();
            ++d.completedRebuilds;
        }
    }

    // ⑥ chunk 实体认领 + 材质同步 + 期望 LOD（含裙边掩码）
    for (auto& [key, st] : d.tiles) {
        if (!st.loaded) {
            continue;
        }
        Binding* binding = d.FindBinding(st.terrain);
        if (binding == nullptr || binding->asset == nullptr) {
            continue;
        }
        const TerrainTileData* tile = binding->asset->Tile(st.cell);
        if (tile == nullptr) {
            continue;
        }
        if (!st.hasChunk || st.materialGeneration != st.dataGeneration) {
            d.EnsureChunk(st, *tile, false);
        } else if (Entity* chunk = d.scene->Find(st.chunk);
                   chunk != nullptr && chunk->tag == "terrain_chunk") {
            // 材质/实体都没变：仅同步地形实体位移（与网格顶点世界坐标抵消）。
            chunk->transform.SetLocalPosition(-binding->worldPos);
        }
        st.desiredLevel = TerrainLodForCell(st.worldCell, anchorWorld, d.config);
    }
    if (d.config.includeSkirt) {
        std::unordered_map<CellCoord, int, CellCoordHash> levelByWorldCell;
        for (const auto& [key, st] : d.tiles) {
            if (st.loaded) {
                levelByWorldCell.emplace(st.worldCell, st.desiredLevel);
            }
        }
        static constexpr int kSideDx[4] = {0, 0, -1, 1};
        static constexpr int kSideDy[4] = {-1, 1, 0, 0};
        for (auto& [key, st] : d.tiles) {
            if (!st.loaded) {
                st.desiredSkirtMask = 0;
                continue;
            }
            u32 mask = 0;
            for (int side = 0; side < 4; ++side) {
                const auto it = levelByWorldCell.find(
                    CellCoord{st.worldCell.x + kSideDx[side], st.worldCell.y + kSideDy[side]});
                // 只在「本级比邻居更粗」的一侧生成裙边：共享边界只保留粗方一堵墙，
                // 避免双方共面重叠（overdraw / 背面 z-fighting 亮线随视角 LOD 跑动）。
                if (it != levelByWorldCell.end() && st.desiredLevel > it->second) {
                    mask |= (1u << side);
                }
            }
            st.desiredSkirtMask = mask;
        }
    } else {
        for (auto& [key, st] : d.tiles) {
            st.desiredSkirtMask = 0;
        }
    }

    // ⑦ 提交网格重建（每 tile 同时在途至多 1 个）
    std::vector<Impl::Job> buildJobs;
    for (auto& [key, st] : d.tiles) {
        if (!st.loaded || st.inFlight) {
            continue;
        }
        if (st.appliedLevel == st.desiredLevel &&
            st.appliedSkirtMask == st.desiredSkirtMask &&
            st.appliedDataGeneration == st.dataGeneration &&
            (st.desiredSkirtMask == 0u || st.appliedSkirtDepth == d.config.skirtDepth)) {
            continue;
        }
        Binding* binding = d.FindBinding(st.terrain);
        if (binding == nullptr || binding->asset == nullptr) {
            continue;
        }
        const TerrainTileData* tile = binding->asset->Tile(st.cell);
        if (tile == nullptr) {
            continue;
        }
        Impl::Job job;
        job.seq = d.nextSeq++;
        job.kind = Impl::JobKind::BuildMesh;
        job.terrain = st.terrain;
        job.cell = st.cell;
        job.worldCell = st.worldCell;
        job.gridOffset = st.gridOffset;
        job.dataGeneration = st.dataGeneration;
        job.lodLevel = st.desiredLevel;
        job.skirtMask = st.desiredSkirtMask;
        job.tile = *tile;
        job.options.lodLevel = st.desiredLevel;
        job.options.includeSkirt = d.config.includeSkirt && st.desiredSkirtMask != 0u;
        job.options.skirtSides = st.desiredSkirtMask;
        job.options.skirtDepth = d.config.skirtDepth;
        job.options.edges = d.GatherEdgeHeights(*binding->asset, st.cell);
        st.inFlight = true;
        st.inFlightSeq = job.seq;
        ++d.submittedRebuilds;
        buildJobs.push_back(std::move(job));
    }
    if (!buildJobs.empty()) {
        {
            std::lock_guard<std::mutex> lock(d.mutex);
            for (Impl::Job& job : buildJobs) {
                d.jobs.push_back(std::move(job));
            }
        }
        d.cv.notify_one();
    }

    // 卸载/淘汰/offset 变化删掉的 chunk 立即兑现，不让旧 chunk 多渲染一帧。
    d.FlushChunkDestroys();

    d.hasLastAnchor = true;
    d.lastAnchorWorld = anchorWorld;
    d.lastComponentSignature = signature;
    d.RefreshComponentStats(anchorWorld);
    d.needsUpdate = false;
}

// ---------------------------------------------------------------------------
// TerrainSystem
// ---------------------------------------------------------------------------

TerrainSystem::TerrainSystem() : m_Impl(std::make_unique<Impl>()) {}

TerrainSystem::~TerrainSystem() { Unbind(); }

void TerrainSystem::Bind(WorldHost& host, Scene& scene, ResourceManager* resources) {
    Impl& d = *m_Impl;
    if (d.running) {
        Unbind();
    }
    d.legacy = true;
    d.host = &host;
    d.scene = &scene;
    d.resources = resources;
    d.config = SanitizeTerrainLodConfig(d.config);
    d.states.clear();
    d.tiles.clear();
    d.bindings.clear();
    d.assets.clear();
    d.ResetCounters();
    d.running = true;
    d.StartWorker();
    host.SetSceneRebuiltCallback([this]() { OnSceneRebuilt(); });
}

void TerrainSystem::Bind(Scene& scene, ResourceManager* resources) {
    Impl& d = *m_Impl;
    if (d.running) {
        Unbind();
    }
    d.legacy = false;
    d.host = nullptr;
    d.scene = &scene;
    d.resources = resources;
    d.config = SanitizeTerrainLodConfig(d.config);
    d.streamCfg = SanitizeTerrainStreamConfig(d.streamCfg);
    d.states.clear();
    d.tiles.clear();
    d.bindings.clear();
    d.assets.clear();
    d.strokePins.clear();
    d.activeTerrain = EntityId{};
    d.chunkDestroyedSinceFlush = false;
    d.ResetCounters();
    d.running = true;
    d.StartWorker();
}

void TerrainSystem::Unbind() {
    Impl& d = *m_Impl;
    WorldHost* boundHost = d.host;
    d.StopWorker();
    if (d.legacy && boundHost != nullptr) {
        boundHost->SetSceneRebuiltCallback(std::function<void()>{});
    }
    if (!d.running && d.host == nullptr && d.scene == nullptr) {
        return;
    }
    if (!d.legacy && d.scene != nullptr) {
        for (auto& [key, st] : d.tiles) {
            d.DestroyChunk(st);
        }
        // 在解绑/清场景指针前兑现 chunk 销毁队列，避免悬空内部实体残留于场景。
        d.FlushChunkDestroys();
        for (auto& [id, binding] : d.bindings) {
            if (Entity* entity = d.scene->Find(id)) {
                if (Terrain* component = entity->Get<Terrain>()) {
                    component->UnbindRuntime();
                }
            }
        }
    }
    d.chunkDestroyedSinceFlush = false;
    d.running = false;
    d.legacy = false;
    d.host = nullptr;
    d.scene = nullptr;
    d.resources = nullptr;
    d.states.clear();
    d.tiles.clear();
    d.bindings.clear();
    d.assets.clear();
    d.strokePins.clear();
    d.activeTerrain = EntityId{};
    d.stats = TerrainSystem::TerrainStats{};
}

bool TerrainSystem::IsBound() const noexcept { return m_Impl->running; }

bool TerrainSystem::IsComponentMode() const noexcept {
    return m_Impl->running && !m_Impl->legacy;
}

void TerrainSystem::OnSceneRebuilt() {
    Impl& d = *m_Impl;
    if (!d.running || d.scene == nullptr) {
        return;
    }
    if (d.legacy) {
        if (d.host == nullptr) {
            return;
        }
        d.SyncLegacyStateSet();
        d.needsUpdate = true;
        return;
    }
    // 组件模式：chunk 由组件派生、不序列化；重建后清运行态（资产内存缓存保留脏 tile），
    // 下一帧 Update 按场景中的 Terrain 组件全量重认领。
    for (auto& [key, st] : d.tiles) {
        if (st.hasChunk) {
            if (Entity* entity = d.scene->Find(st.chunk);
                entity != nullptr && entity->tag == "terrain_chunk") {
                d.scene->DestroyEntity(st.chunk);
            }
            d.chunkDestroyedSinceFlush = true;
        }
    }
    for (auto& [id, binding] : d.bindings) {
        if (Entity* entity = d.scene->Find(id)) {
            if (Terrain* component = entity->Get<Terrain>()) {
                component->UnbindRuntime();
            }
        }
    }
    d.tiles.clear();
    d.bindings.clear();
    d.activeTerrain = EntityId{};
    d.strokePins.clear();
    d.hasLastAnchor = false;
    d.needsUpdate = true;
    // chunk 子实体已入队销毁：立即兑现（否则编辑态不跑 Scene::Update 时会残留渲染）。
    d.FlushChunkDestroys();
}

void TerrainSystem::RemoveTerrain(EntityId terrainEntity) {
    Impl& d = *m_Impl;
    if (!d.running || d.legacy || d.scene == nullptr || terrainEntity.IsNull()) {
        return;
    }
    d.EraseTerrainTiles(terrainEntity, false);
    d.bindings.erase(terrainEntity);
    if (d.activeTerrain == terrainEntity) {
        d.activeTerrain = EntityId{};
    }
    d.FlushChunkDestroys();
    d.hasLastAnchor = false;
    d.needsUpdate = true;
}

u64 TerrainSystem::TerrainEntityUid(EntityId terrainEntity) const {
    const Impl& d = *m_Impl;
    if (!d.running || d.legacy || d.scene == nullptr || terrainEntity.IsNull()) {
        return 0;
    }
    const Entity* entity = d.scene->Find(terrainEntity);
    if (entity == nullptr || entity->Get<Terrain>() == nullptr) {
        return 0;
    }
    return entity->uid;
}

EntityId TerrainSystem::TerrainEntityByUid(u64 uid) const {
    const Impl& d = *m_Impl;
    if (!d.running || d.legacy || d.scene == nullptr || uid == 0) {
        return EntityId{};
    }
    const Entity* entity = d.scene->FindByUid(uid);
    if (entity == nullptr || entity->Get<Terrain>() == nullptr) {
        return EntityId{};
    }
    return entity->id;
}

void TerrainSystem::Update(float dt, const glm::vec3& cameraPos) {
    Impl& d = *m_Impl;
    if (!d.running || d.scene == nullptr) {
        return;
    }
    if (d.legacy) {
        d.UpdateLegacy(dt, cameraPos);
    } else {
        d.UpdateComponent(this, cameraPos);
    }
}

void TerrainSystem::Invalidate(const CellCoord& cell) {
    Impl& d = *m_Impl;
    if (!d.running) {
        return;
    }
    if (d.legacy) {
        bool touched = false;
        const auto bump = [&d, &touched](const CellCoord& coord) {
            const auto it = d.states.find(coord);
            if (it != d.states.end()) {
                it->second.dataGeneration = d.nextGeneration++;
                touched = true;
            }
        };
        bump(cell);
        bump(CellCoord{cell.x - 1, cell.y});
        bump(CellCoord{cell.x + 1, cell.y});
        bump(CellCoord{cell.x, cell.y - 1});
        bump(CellCoord{cell.x, cell.y + 1});
        if (touched) {
            d.needsUpdate = true;
        }
        return;
    }
    for (auto& [key, st] : d.tiles) {
        const int dx = st.worldCell.x - cell.x;
        const int dy = st.worldCell.y - cell.y;
        const int adx = dx < 0 ? -dx : dx;
        const int ady = dy < 0 ? -dy : dy;
        if (adx + ady <= 1) {
            st.dataGeneration = d.nextGeneration++;
            st.boundsValid = false;
            d.needsUpdate = true;
        }
    }
}

bool TerrainSystem::SampleHeightFor(const Terrain& terrain, float x, float z, float& out) const {
    const Impl& d = *m_Impl;
    if (d.legacy || !d.running) {
        return false;
    }
    const auto bit = d.bindings.find(terrain.OwnerEntity());
    if (bit == d.bindings.end() || bit->second.asset == nullptr) {
        return false;
    }
    const CellCoord cell = terrain.WorldToTileCell(x, z);
    const auto it = d.tiles.find(Impl::TileKey{terrain.OwnerEntity(), cell});
    if (it == d.tiles.end() || !it->second.loaded) {
        return false;
    }
    const TerrainTileData* tile = bit->second.asset->Tile(cell);
    if (tile == nullptr) {
        return false;
    }
    return tile->SampleHeight(x, z, out, terrain.gridOffset);
}

bool TerrainSystem::IsTileResident(const Terrain& terrain, const CellCoord& tile) const {
    const Impl& d = *m_Impl;
    if (d.legacy || !d.running) {
        return false;
    }
    const auto it = d.tiles.find(Impl::TileKey{terrain.OwnerEntity(), tile});
    return it != d.tiles.end() && it->second.loaded;
}

const TerrainTileData* TerrainSystem::TileOf(const Terrain& terrain,
                                            const CellCoord& tile) const {
    const Impl& d = *m_Impl;
    if (d.legacy || !d.running) {
        return nullptr;
    }
    const auto it = d.tiles.find(Impl::TileKey{terrain.OwnerEntity(), tile});
    if (it == d.tiles.end() || !it->second.loaded) {
        return nullptr;
    }
    const auto bit = d.bindings.find(terrain.OwnerEntity());
    if (bit == d.bindings.end() || bit->second.asset == nullptr) {
        return nullptr;
    }
    return bit->second.asset->Tile(tile);
}

bool TerrainSystem::SampleHeight(float x, float z, float& out) const {
    const Impl& d = *m_Impl;
    if (!d.running || d.scene == nullptr) {
        return false;
    }
    if (d.legacy) {
        const TerrainTileData* tile = d.host->TerrainOf(WorldToCell(x, z));
        if (tile == nullptr) {
            return false;
        }
        return tile->SampleHeight(x, z, out);
    }
    for (const auto& [id, binding] : d.bindings) {
        if (binding.asset == nullptr) {
            continue;
        }
        const Entity* entity = d.scene->Find(id);
        if (entity == nullptr) {
            continue;
        }
        const Terrain* component = entity->Get<Terrain>();
        if (component == nullptr) {
            continue;
        }
        const CellCoord cell = component->WorldToTileCell(x, z);
        const auto it = d.tiles.find(Impl::TileKey{id, cell});
        if (it == d.tiles.end() || !it->second.loaded) {
            continue;
        }
        const TerrainTileData* tile = binding.asset->Tile(cell);
        if (tile != nullptr && tile->SampleHeight(x, z, out, component->gridOffset)) {
            return true;
        }
    }
    return false;
}

EntityId TerrainSystem::ChunkEntityOf(const CellCoord& worldCell) const {
    const Impl& d = *m_Impl;
    if (!d.running) {
        return EntityId{};
    }
    if (d.legacy) {
        if (d.host == nullptr) {
            return EntityId{};
        }
        const EntityId id = d.host->TerrainEntityOf(worldCell);
        if (id.IsNull()) {
            return EntityId{};
        }
        if (d.scene != nullptr && d.scene->Find(id) == nullptr) {
            return EntityId{};
        }
        return id;
    }
    for (const auto& [key, st] : d.tiles) {
        if (st.worldCell == worldCell && st.hasChunk) {
            if (d.scene != nullptr && d.scene->Find(st.chunk) != nullptr) {
                return st.chunk;
            }
        }
    }
    return EntityId{};
}

EntityId TerrainSystem::TerrainEntityOf(const CellCoord& cell) const {
    const Impl& d = *m_Impl;
    if (!d.running) {
        return EntityId{};
    }
    if (d.legacy) {
        return ChunkEntityOf(cell);
    }
    // 组件模式：按资产格号在已绑定地形中查找（offset=0 时与 ChunkEntityOf 等价）
    for (const auto& [id, binding] : d.bindings) {
        if (d.scene == nullptr) {
            break;
        }
        const Entity* entity = d.scene->Find(id);
        if (entity == nullptr) {
            continue;
        }
        const Terrain* component = entity->Get<Terrain>();
        if (component == nullptr) {
            continue;
        }
        if (component->IsCellInRange(cell)) {
            return ChunkEntityOf(OffsetCell(cell, component->gridOffset));
        }
    }
    return EntityId{};
}

int TerrainSystem::SyncTerrainColliders() {
    Impl& d = *m_Impl;
    if (!d.running || d.scene == nullptr) {
        return 0;
    }
    if (d.legacy) {
        if (d.host == nullptr) {
            return 0;
        }
        int synced = 0;
        for (const CellCoord& coord : d.host->TerrainCells()) {
            const TerrainTileData* tile = d.host->TerrainOf(coord);
            if (tile == nullptr) {
                continue;
            }
            Entity* entity = d.scene->Find(d.host->TerrainEntityOf(coord));
            if (entity == nullptr) {
                continue;
            }
            SyncTerrainCollider(*entity, BuildTerrainCollisionMesh(*tile), synced);
        }
        return synced;
    }
    int synced = 0;
    for (auto& [key, st] : d.tiles) {
        if (!st.loaded || !st.hasChunk) {
            continue;
        }
        Impl::Binding* binding = d.FindBinding(st.terrain);
        if (binding == nullptr || binding->asset == nullptr) {
            continue;
        }
        const TerrainTileData* tile = binding->asset->Tile(st.cell);
        if (tile == nullptr) {
            continue;
        }
        Entity* entity = d.scene->Find(st.chunk);
        if (entity == nullptr) {
            continue;
        }
        SyncTerrainCollider(*entity, BuildTerrainCollisionMesh(*tile, st.gridOffset), synced);
    }
    return synced;
}

void TerrainSystem::SetConfig(const TerrainLodConfig& config) {
    m_Impl->config = SanitizeTerrainLodConfig(config);
    m_Impl->needsUpdate = true;
}

const TerrainLodConfig& TerrainSystem::Config() const noexcept { return m_Impl->config; }

void TerrainSystem::SetForceLod0(bool force) {
    m_Impl->config.forceLod0 = force;
    m_Impl->needsUpdate = true;
}

void TerrainSystem::SetStreamConfig(const TerrainStreamConfig& config) {
    m_Impl->streamCfg = SanitizeTerrainStreamConfig(config);
    m_Impl->needsUpdate = true;
}

const TerrainStreamConfig& TerrainSystem::StreamConfig() const noexcept {
    return m_Impl->streamCfg;
}

void TerrainSystem::SetStreamingEnabled(bool enabled) {
    m_Impl->streamingEnabled = enabled;
    m_Impl->needsUpdate = true;
}

bool TerrainSystem::IsStreamingEnabled() const noexcept { return m_Impl->streamingEnabled; }

const TerrainSystem::TerrainStats& TerrainSystem::Stats() const noexcept { return m_Impl->stats; }

bool TerrainSystem::IsSettled() const noexcept {
    const Impl& d = *m_Impl;
    if (!d.running) {
        return true;
    }
    if (d.needsUpdate || d.stats.pendingRebuilds != 0 || d.stats.pendingLoads != 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(d.mutex);
    return d.done.empty() && d.jobs.empty();
}

// ---- 活动地形 / 编辑入口 ----

void TerrainSystem::SetActiveTerrain(EntityId entity) {
    Impl& d = *m_Impl;
    if (d.scene == nullptr || entity.IsNull()) {
        d.activeTerrain = EntityId{};
        return;
    }
    Entity* found = d.scene->Find(entity);
    if (found == nullptr || found->Get<Terrain>() == nullptr) {
        d.activeTerrain = EntityId{};
        return;
    }
    d.activeTerrain = entity;
}

EntityId TerrainSystem::ActiveTerrainEntity() const {
    Impl& d = *m_Impl;
    if (d.activeTerrain.IsNull() || d.scene == nullptr) {
        return EntityId{};
    }
    Entity* entity = d.scene->Find(d.activeTerrain);
    if (entity == nullptr || entity->Get<Terrain>() == nullptr) {
        return EntityId{};
    }
    return d.activeTerrain;
}

Terrain* TerrainSystem::ActiveTerrain() { return const_cast<Terrain*>(std::as_const(*this).ActiveTerrain()); }

const Terrain* TerrainSystem::ActiveTerrain() const {
    const Impl& d = *m_Impl;
    if (d.activeTerrain.IsNull() || d.scene == nullptr) {
        return nullptr;
    }
    const Entity* entity = d.scene->Find(d.activeTerrain);
    if (entity == nullptr) {
        return nullptr;
    }
    return entity->Get<Terrain>();
}

TerrainDataAsset* TerrainSystem::ActiveAsset() {
    Impl& d = *m_Impl;
    if (d.legacy || !d.running) {
        return nullptr;
    }
    const EntityId id = ActiveTerrainEntity();
    if (id.IsNull()) {
        return nullptr;
    }
    Impl::Binding* binding = d.FindBinding(id);
    return binding == nullptr ? nullptr : binding->asset.get();
}

TerrainDataAsset* TerrainSystem::AssetOf(EntityId terrainEntity) {
    Impl& d = *m_Impl;
    if (d.legacy || !d.running) {
        return nullptr;
    }
    // 懒补建绑定：撤销/结构重载后在下一次 UpdateComponent 之前也能直接取到资产。
    Impl::Binding* binding = d.EnsureBinding(terrainEntity);
    return binding == nullptr ? nullptr : binding->asset.get();
}

bool TerrainSystem::IsActiveTileResident(const CellCoord& tile) const {
    return IsTileResidentFor(ActiveTerrainEntity(), tile);
}

Terrain* TerrainSystem::TerrainFor(EntityId terrainEntity) {
    Impl& d = *m_Impl;
    if (d.legacy || !d.running || d.scene == nullptr || terrainEntity.IsNull()) {
        return nullptr;
    }
    Entity* entity = d.scene->Find(terrainEntity);
    return entity != nullptr ? entity->Get<Terrain>() : nullptr;
}

const Terrain* TerrainSystem::TerrainFor(EntityId terrainEntity) const {
    return const_cast<TerrainSystem*>(this)->TerrainFor(terrainEntity);
}

bool TerrainSystem::IsTileResidentFor(EntityId terrainEntity, const CellCoord& tile) const {
    const Impl& d = *m_Impl;
    if (terrainEntity.IsNull()) {
        return false;
    }
    const auto it = d.tiles.find(Impl::TileKey{terrainEntity, tile});
    return it != d.tiles.end() && it->second.loaded;
}

const TerrainTileData* TerrainSystem::ActiveTile(const CellCoord& tile) const {
    return TileFor(ActiveTerrainEntity(), tile);
}

const TerrainTileData* TerrainSystem::TileFor(EntityId terrainEntity,
                                              const CellCoord& tile) const {
    const Impl& d = *m_Impl;
    if (!IsTileResidentFor(terrainEntity, tile)) {
        return nullptr;
    }
    const auto bit = d.bindings.find(terrainEntity);
    if (bit == d.bindings.end() || bit->second.asset == nullptr) {
        return nullptr;
    }
    return bit->second.asset->Tile(tile);
}

TerrainTileData* TerrainSystem::EditActiveTile(const CellCoord& tile) {
    return EditTileFor(ActiveTerrainEntity(), tile);
}

TerrainTileData* TerrainSystem::EditTileFor(EntityId terrainEntity, const CellCoord& tile) {
    Impl& d = *m_Impl;
    if (!IsTileResidentFor(terrainEntity, tile)) {
        return nullptr;
    }
    auto bit = d.bindings.find(terrainEntity);
    if (bit == d.bindings.end() || bit->second.asset == nullptr) {
        return nullptr;
    }
    return bit->second.asset->Edit(tile);
}

void TerrainSystem::MarkTileDirtyFor(EntityId terrainEntity, const CellCoord& tile) {
    Impl& d = *m_Impl;
    if (terrainEntity.IsNull()) {
        return;
    }
    Impl::Binding* binding = d.FindBinding(terrainEntity);
    if (binding == nullptr || binding->asset == nullptr) {
        return;
    }
    if (binding->asset->IsInRange(tile)) {
        binding->asset->MarkTileDirty(tile);
    }
    if (const auto it = d.tiles.find(Impl::TileKey{terrainEntity, tile}); it != d.tiles.end()) {
        it->second.boundsValid = false;
    }
}

void TerrainSystem::NotifyActiveTileReplaced(const CellCoord& tile) {
    Impl& d = *m_Impl;
    const EntityId id = ActiveTerrainEntity();
    if (id.IsNull()) {
        return;
    }
    Impl::Binding* binding = d.FindBinding(id);
    if (binding == nullptr || binding->asset == nullptr) {
        return;
    }
    if (binding->asset->IsInRange(tile)) {
        binding->asset->MarkTileDirty(tile);
    }
    const auto it = d.tiles.find(Impl::TileKey{id, tile});
    if (it == d.tiles.end()) {
        return;
    }
    Impl::ComponentTile& st = it->second;
    st.dataGeneration = d.nextGeneration++;
    st.boundsValid = false;
    if (st.loaded) {
        if (const TerrainTileData* data = binding->asset->Tile(tile)) {
            d.EnsureChunk(st, *data, true);
        }
    }
    d.needsUpdate = true;
}

bool TerrainSystem::WriteTile(EntityId terrainEntity, const CellCoord& tile,
                              const TerrainTileData& data, bool markDirty) {
    Impl& d = *m_Impl;
    if (d.legacy || !d.running) {
        return false;
    }
    Impl::Binding* binding = d.EnsureBinding(terrainEntity);
    if (binding == nullptr || binding->asset == nullptr || !binding->asset->IsInRange(tile)) {
        return false;
    }
    if (data.cell != tile) {
        return false;
    }
    if (!binding->asset->SetTile(tile, data)) {
        return false;
    }
    if (markDirty) {
        binding->asset->MarkTileDirty(tile);
    }
    const auto it = d.tiles.find(Impl::TileKey{terrainEntity, tile});
    if (it != d.tiles.end()) {
        const CellCoord worldCell = OffsetCell(tile, binding->lastOffset);
        it->second.loaded = true;
        it->second.loadFailed = false;
        it->second.dataGeneration = d.nextGeneration++;
        it->second.boundsValid = false;
        // 跨 tile 连续法线：写入会改变边界高度，四邻也需重建（与 Invalidate 同口径）。
        for (auto& [key, st] : d.tiles) {
            if (st.terrain != terrainEntity || &st == &it->second) {
                continue;
            }
            const int dx = st.worldCell.x - worldCell.x;
            const int dy = st.worldCell.y - worldCell.y;
            if ((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) <= 1) {
                st.dataGeneration = d.nextGeneration++;
            }
        }
        d.needsUpdate = true;
    }
    return true;
}

void TerrainSystem::SetStrokePins(const std::vector<CellCoord>& tiles) {
    m_Impl->strokePins = tiles;
}

const std::vector<CellCoord>& TerrainSystem::StrokePins() const { return m_Impl->strokePins; }

bool TerrainSystem::Raycast(const glm::vec3& origin, const glm::vec3& dir,
                            TerrainRayHit& out) const {
    Impl& d = *m_Impl;
    out = TerrainRayHit{};
    if (d.legacy || !d.running || d.scene == nullptr) {
        return false;
    }
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
        !std::isfinite(dir.x) || !std::isfinite(dir.y) || !std::isfinite(dir.z)) {
        return false;
    }
    if (!(glm::dot(dir, dir) > 1.0e-12f)) {
        return false;
    }
    float bestT = std::numeric_limits<float>::infinity();
    const Impl::ComponentTile* best = nullptr;
    CellCoord bestCell{};
    for (const auto& [key, st] : d.tiles) {
        if (!st.loaded) {
            continue;
        }
        const auto bit = d.bindings.find(st.terrain);
        if (bit == d.bindings.end() || bit->second.asset == nullptr) {
            continue;
        }
        const TerrainTileData* tile = bit->second.asset->Tile(st.cell);
        if (tile == nullptr) {
            continue;
        }
        const glm::vec3 tileOrigin = TileWorldOrigin(st.cell, st.gridOffset);
        const float minX = tileOrigin.x - 1.0e-3f;
        const float maxX = tileOrigin.x + kWorldCellSize + 1.0e-3f;
        const float minZ = tileOrigin.z - 1.0e-3f;
        const float maxZ = tileOrigin.z + kWorldCellSize + 1.0e-3f;
        // 高度范围缓存（数据写脏时失效）：避免每次射线遍历 256 tile × 289 顶点。
        if (!st.boundsValid) {
            float lo = tile->heights[0];
            float hi = lo;
            for (const float h : tile->heights) {
                lo = std::min(lo, h);
                hi = std::max(hi, h);
            }
            st.boundsMinY = lo;
            st.boundsMaxY = hi;
            st.boundsValid = true;
        }
        const float minY = st.boundsMinY - 1.0e-3f;
        const float maxY = st.boundsMaxY + 1.0e-3f;
        float tMin = 0.0f;
        float tMax = std::numeric_limits<float>::infinity();
        if (!RaySlab(origin.x, dir.x, minX, maxX, tMin, tMax) ||
            !RaySlab(origin.y, dir.y, minY, maxY, tMin, tMax) ||
            !RaySlab(origin.z, dir.z, minZ, maxZ, tMin, tMax)) {
            continue;
        }
        for (int row = 0; row < kTerrainCellQuads; ++row) {
            for (int col = 0; col < kTerrainCellQuads; ++col) {
                const std::size_t i00 =
                    static_cast<std::size_t>(row) * kTerrainTileGrid + static_cast<std::size_t>(col);
                const std::size_t i10 = i00 + 1u;
                const std::size_t i01 = i00 + kTerrainTileGrid;
                const std::size_t i11 = i01 + 1u;
                const float x0 = tileOrigin.x + static_cast<float>(col) * kTerrainVertexPitch;
                const float x1 = tileOrigin.x + static_cast<float>(col + 1) * kTerrainVertexPitch;
                const float z0 = tileOrigin.z + static_cast<float>(row) * kTerrainVertexPitch;
                const float z1 = tileOrigin.z + static_cast<float>(row + 1) * kTerrainVertexPitch;
                const glm::vec3 topLeft{x0, tile->heights[i00], z0};
                const glm::vec3 topRight{x1, tile->heights[i10], z0};
                const glm::vec3 bottomLeft{x0, tile->heights[i01], z1};
                const glm::vec3 bottomRight{x1, tile->heights[i11], z1};
                float t = 0.0f;
                if (RayTriangle(origin, dir, topLeft, bottomLeft, topRight, t) && t < bestT) {
                    bestT = t;
                    best = &st;
                    bestCell = st.cell;
                }
                if (RayTriangle(origin, dir, topRight, bottomLeft, bottomRight, t) && t < bestT) {
                    bestT = t;
                    best = &st;
                    bestCell = st.cell;
                }
            }
        }
    }
    if (best == nullptr) {
        return false;
    }
    out.hit = true;
    out.point = origin + dir * bestT;
    out.cell = bestCell;
    out.worldCell = best->worldCell;
    out.terrainEntity = best->terrain;
    out.height = out.point.y;
    return true;
}

void TerrainSystem::GatherBrushCells(float cx, float cz, float radius,
                                     std::vector<CellCoord>& outResident,
                                     std::vector<CellCoord>& outMissing) const {
    GatherBrushCellsFor(ActiveTerrainEntity(), cx, cz, radius, outResident, outMissing);
}

void TerrainSystem::GatherBrushCellsFor(EntityId terrainEntity, float cx, float cz, float radius,
                                        std::vector<CellCoord>& outResident,
                                        std::vector<CellCoord>& outMissing) const {
    Impl& d = *m_Impl;
    outResident.clear();
    outMissing.clear();
    if (d.legacy || !d.running || d.scene == nullptr || terrainEntity.IsNull()) {
        return;
    }
    if (!std::isfinite(cx) || !std::isfinite(cz) || !std::isfinite(radius) || !(radius > 0.0f)) {
        return;
    }
    const Entity* terrainEntityPtr = d.scene->Find(terrainEntity);
    const Terrain* component =
        terrainEntityPtr != nullptr ? terrainEntityPtr->Get<Terrain>() : nullptr;
    if (component == nullptr) {
        return;
    }
    const EntityId activeId = terrainEntity;
    const CellCoord offset = component->gridOffset;
    const CellCoord minWorld = WorldToCell(cx - radius, cz - radius);
    const CellCoord maxWorld = WorldToCell(cx + radius, cz + radius);
    const float radiusSq = radius * radius;
    for (int wy = minWorld.y; wy <= maxWorld.y; ++wy) {
        for (int wx = minWorld.x; wx <= maxWorld.x; ++wx) {
            const CellCoord worldCell{wx, wy};
            const glm::vec3 origin = CellOrigin(worldCell);
            bool touches = false;
            for (int row = 0; row < kTerrainTileGrid && !touches; ++row) {
                const float vz = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
                const float dz = vz - cz;
                const float dzSq = dz * dz;
                if (dzSq > radiusSq) {
                    continue;
                }
                for (int col = 0; col < kTerrainTileGrid; ++col) {
                    const float vx = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
                    const float dx = vx - cx;
                    if (dx * dx + dzSq <= radiusSq) {
                        touches = true;
                        break;
                    }
                }
            }
            if (!touches) {
                continue;
            }
            const CellCoord cell{wx - offset.x, wy - offset.y};
            const auto it = d.tiles.find(Impl::TileKey{activeId, cell});
            const bool inRange = component->IsCellInRange(cell);
            if (inRange && it != d.tiles.end() && it->second.loaded) {
                outResident.push_back(cell);
            } else {
                outMissing.push_back(cell);
            }
        }
    }
    std::sort(outResident.begin(), outResident.end());
    std::sort(outMissing.begin(), outMissing.end());
}

bool TerrainSystem::SaveDirtyAssets(std::string* error) {
    Impl& d = *m_Impl;
    if (d.legacy || !d.running) {
        return true;
    }
    for (auto& [dir, asset] : d.assets) {
        if (asset == nullptr || asset->DirtyCount() == 0) {
            continue;
        }
        std::string localError;
        if (!asset->SaveDirty(&localError)) {
            if (error != nullptr) {
                *error = localError.empty() ? ("保存地形资产失败: " + dir) : localError;
            }
            GS_LOG_ERROR("地形: 保存资产 '{}' 失败: {}", dir, localError);
            return false;
        }
    }
    return true;
}

int TerrainSystem::DirtyTileCount() const {
    const Impl& d = *m_Impl;
    if (d.legacy || !d.running) {
        return 0;
    }
    int total = 0;
    for (const auto& [dir, asset] : d.assets) {
        if (asset != nullptr) {
            total += static_cast<int>(asset->DirtyCount());
        }
    }
    return total;
}

std::size_t TerrainSystem::TerrainCount() const {
    const Impl& d = *m_Impl;
    if (d.legacy) {
        return d.states.size();
    }
    return d.bindings.size();
}

std::size_t TerrainSystem::TestOnlyJobCount() const {
    const Impl& d = *m_Impl;
    std::lock_guard<std::mutex> lock(d.mutex);
    return d.jobs.size() + d.done.size();
}

} // namespace gs
