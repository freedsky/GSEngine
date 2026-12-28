#include "framework/Terrain/TerrainSystem.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "framework/Scene.h"
#include "framework/World/WorldHost.h"
#include "framework/physics/Collider3D.h"

namespace gs {

struct TerrainSystem::Impl {
    struct TileState {
        int desiredLevel = 0;
        u32 desiredSkirtMask = 0;
        int appliedLevel = -1; // -1 = 宿主初始全分辨率无 skirt 网格，尚未由 TerrainSystem 替换
        u32 appliedSkirtMask = 0;
        float appliedSkirtDepth = 0.0f;
        u64 dataGeneration = 0;
        u64 appliedDataGeneration = 0;
        bool inFlight = false;
        u64 inFlightSeq = 0;
        std::size_t appliedVertices = kTerrainTileVertices;
        std::size_t appliedIndices = TerrainLodBaseIndexCount(0);
    };

    struct Job {
        u64 seq = 0;
        CellCoord cell{};
        u64 dataGeneration = 0;
        int lodLevel = 0;
        u32 skirtMask = 0;
        TerrainTileData tile;
        TerrainMeshOptions options;
    };

    struct Result {
        u64 seq = 0;
        CellCoord cell{};
        u64 dataGeneration = 0;
        int lodLevel = 0;
        u32 skirtMask = 0;
        float skirtDepth = 0.0f;
        MeshData mesh;
    };

    WorldHost* host = nullptr;
    Scene* scene = nullptr;
    ResourceManager* resources = nullptr;
    TerrainLodConfig config{};
    bool running = false;
    bool needsUpdate = true;

    std::unordered_map<CellCoord, TileState, CellCoordHash> states;
    u64 nextGeneration = 1;
    u64 nextSeq = 1;
    u64 submittedRebuilds = 0;
    u64 completedRebuilds = 0;
    u64 staleDrops = 0;
    TerrainSystem::TerrainStats stats;

    std::thread worker;
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::deque<Job> jobs;
    std::deque<Result> done;
    bool stop = false;

    void StartWorker() {
        stop = false;
        jobs.clear();
        done.clear();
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
            MeshData mesh = BuildTerrainMesh(job.tile, job.options);
            lock.lock();
            Result result;
            result.seq = job.seq;
            result.cell = job.cell;
            result.dataGeneration = job.dataGeneration;
            result.lodLevel = job.lodLevel;
            result.skirtMask = job.skirtMask;
            result.skirtDepth = job.options.skirtDepth;
            result.mesh = std::move(mesh);
            done.push_back(std::move(result));
        }
    }

    void RefreshStats(const CellCoord& anchor) {
        TerrainSystem::TerrainStats next;
        next.anchorCell = anchor;
        next.residentTiles = static_cast<int>(states.size());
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
};

TerrainSystem::TerrainSystem() : m_Impl(std::make_unique<Impl>()) {}

TerrainSystem::~TerrainSystem() { Unbind(); }

void TerrainSystem::Bind(WorldHost& host, Scene& scene, ResourceManager* resources) {
    Impl& d = *m_Impl;
    if (d.running) {
        Unbind();
    }
    d.host = &host;
    d.scene = &scene;
    d.resources = resources;
    d.config = SanitizeTerrainLodConfig(d.config);
    d.states.clear();
    d.nextGeneration = 1;
    d.nextSeq = 1;
    d.submittedRebuilds = 0;
    d.completedRebuilds = 0;
    d.staleDrops = 0;
    d.stats = TerrainSystem::TerrainStats{};
    d.running = true;
    d.needsUpdate = true;
    d.StartWorker();
    host.SetSceneRebuiltCallback([this]() { OnSceneRebuilt(); });
}

void TerrainSystem::Unbind() {
    Impl& d = *m_Impl;
    WorldHost* boundHost = d.host;
    d.StopWorker();
    if (boundHost != nullptr) {
        boundHost->SetSceneRebuiltCallback(std::function<void()>{});
    }
    if (!d.running && d.host == nullptr) {
        return;
    }
    d.running = false;
    d.host = nullptr;
    d.scene = nullptr;
    d.resources = nullptr;
    d.states.clear();
    d.stats = TerrainSystem::TerrainStats{};
}

bool TerrainSystem::IsBound() const noexcept { return m_Impl->running; }

void TerrainSystem::OnSceneRebuilt() {
    Impl& d = *m_Impl;
    if (!d.running || d.host == nullptr) {
        return;
    }
    const std::vector<CellCoord> resident = d.host->TerrainCells();
    std::unordered_set<CellCoord, CellCoordHash> residentSet;
    residentSet.reserve(resident.size() * 2u + 1u);
    for (const CellCoord& coord : resident) {
        residentSet.insert(coord);
    }
    for (auto it = d.states.begin(); it != d.states.end();) {
        if (!residentSet.contains(it->first)) {
            it = d.states.erase(it);
        } else {
            ++it;
        }
    }
    for (const CellCoord& coord : resident) {
        const auto [it, inserted] = d.states.try_emplace(coord);
        if (inserted) {
            it->second.dataGeneration = d.nextGeneration++;
        }
    }
    d.needsUpdate = true;
}

void TerrainSystem::Update(float /*dt*/, const glm::vec3& cameraPos) {
    Impl& d = *m_Impl;
    if (!d.running || d.host == nullptr) {
        return;
    }
    d.config = SanitizeTerrainLodConfig(d.config);
    const TerrainLodConfig& cfg = d.config;
    const CellCoord anchor = WorldToCell(cameraPos);
    const std::vector<CellCoord> resident = d.host->TerrainCells();

    std::unordered_set<CellCoord, CellCoordHash> residentSet;
    residentSet.reserve(resident.size() * 2u + 1u);
    for (const CellCoord& coord : resident) {
        residentSet.insert(coord);
    }
    for (auto it = d.states.begin(); it != d.states.end();) {
        if (!residentSet.contains(it->first)) {
            it = d.states.erase(it);
        } else {
            ++it;
        }
    }
    for (const CellCoord& coord : resident) {
        const auto [it, inserted] = d.states.try_emplace(coord);
        if (inserted) {
            it->second.dataGeneration = d.nextGeneration++;
        }
        it->second.desiredLevel = TerrainLodForCell(coord, anchor, cfg);
    }
    // 裙边按边生成：仅当该边相邻驻留 tile 的目标 LOD 不同时置位。
    if (cfg.includeSkirt) {
        static constexpr int kSideDx[4] = {0, 0, -1, 1}; // bit0 −Z bit1 +Z bit2 −X bit3 +X
        static constexpr int kSideDy[4] = {-1, 1, 0, 0};
        for (auto& [coord, state] : d.states) {
            u32 mask = 0;
            for (int side = 0; side < 4; ++side) {
                const CellCoord neighbor{coord.x + kSideDx[side], coord.y + kSideDy[side]};
                const auto it = d.states.find(neighbor);
                if (it != d.states.end() && it->second.desiredLevel != state.desiredLevel) {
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

    // ① 收割后台结果：过期结果直接丢弃（不占替换预算）；有效结果受每帧预算限制。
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

    // ② 提交缺失重建（每 cell 同时在途至多 1 个；目标级/数据代次以提交时的 tile 快照生成）。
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

    d.RefreshStats(anchor);
    d.needsUpdate = false;
}

void TerrainSystem::Invalidate(const CellCoord& cell) {
    Impl& d = *m_Impl;
    if (!d.running) {
        return;
    }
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
}

bool TerrainSystem::SampleHeight(float x, float z, float& out) const {
    const Impl& d = *m_Impl;
    if (!d.running || d.host == nullptr) {
        return false;
    }
    const TerrainTileData* tile = d.host->TerrainOf(WorldToCell(x, z));
    if (tile == nullptr) {
        return false;
    }
    return tile->SampleHeight(x, z, out);
}

EntityId TerrainSystem::TerrainEntityOf(const CellCoord& cell) const {
    const Impl& d = *m_Impl;
    if (!d.running || d.host == nullptr) {
        return EntityId{};
    }
    const EntityId id = d.host->TerrainEntityOf(cell);
    if (id.IsNull()) {
        return EntityId{};
    }
    if (d.scene != nullptr && d.scene->Find(id) == nullptr) {
        return EntityId{};
    }
    return id;
}

int TerrainSystem::SyncTerrainColliders() {
    Impl& d = *m_Impl;
    if (!d.running || d.host == nullptr || d.scene == nullptr) {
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
        TerrainCollisionMesh mesh = BuildTerrainCollisionMesh(*tile);
        Collider3D* collider = entity->Get<Collider3D>();
        if (collider == nullptr) {
            collider = &entity->Add<Collider3D>();
        } else if (collider->shape == ShapeType3D::ConcaveMesh &&
                   !collider->isTrigger && collider->offset == glm::vec3{0.0f} &&
                   collider->rotation == glm::quat{1.0f, 0.0f, 0.0f, 0.0f} &&
                   collider->meshVertices == mesh.vertices &&
                   collider->meshIndices == mesh.indices) {
            ++synced;
            continue;
        }
        collider->shape = ShapeType3D::ConcaveMesh;
        collider->meshVertices = std::move(mesh.vertices);
        collider->meshIndices = std::move(mesh.indices);
        collider->offset = glm::vec3{0.0f, 0.0f, 0.0f};
        collider->rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
        collider->isTrigger = false;
        ++synced;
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

const TerrainSystem::TerrainStats& TerrainSystem::Stats() const noexcept { return m_Impl->stats; }

bool TerrainSystem::IsSettled() const noexcept {
    const Impl& d = *m_Impl;
    if (!d.running) {
        return true;
    }
    if (d.needsUpdate || d.stats.pendingRebuilds != 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(d.mutex);
    return d.done.empty() && d.jobs.empty();
}

} // namespace gs
