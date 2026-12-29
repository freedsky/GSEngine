#pragma once

// ---- TerrainSystem（R2 地形运行态：组件驱动 + tile 驻留 + LOD 网格）------------
// R2 后地形运行态的唯一拥有者（WorldHost 不再有地形通道）：
//   - Bind(Scene&, ResourceManager*) 后每帧 Update 扫描场景 Terrain 组件（结构代次惰性索引），
//     同步「已绑定地形」表：加载 TerrainDataAsset、tile 驻留、chunk 内部实体、LOD 网格；
//   - tile 驻留：流送开（运行态默认）按锚点环 + LRU 容量 + 每帧装载预算进出；
//     流送关（编辑器默认，SetStreamingEnabled(false)）：全部 tile 一次装齐（看全貌），
//     LOD 仍按相机距离选级；
//   - 渲染 chunk = 每 tile 一个内部实体（tag "terrain_chunk"、uid=0、不序列化、不可拾取），
//     挂在地形实体下（local position = -地形实体世界位置，网格顶点为带 gridOffset 的世界坐标）；
//   - 后台单 worker（任务两类：LoadTile 解码 / BuildMesh 网格生成），主线程预算内收割替换；
//   - 坐标派生统一走 TileWorldOrigin(cell, gridOffset)；默认 offset=0 与旧路径逐位一致；
//   - 笔刷/编辑入口（活动地形）：ActiveTerrain / ActiveAsset / EditActiveTile / Raycast /
//     GatherBrushCells / SetStrokePins + Invalidate。

#include <array>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/Terrain/TerrainLod.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Entity.h"
#include "framework/Terrain/Terrain.h"

namespace gs {

class ResourceManager;
class Scene;
class TerrainDataAsset;
class WorldHost;

// 地形笔刷射线命中（R2 从 TerrainEdit.h 收口到 framework 层）。
struct TerrainRayHit {
    bool hit = false;
    glm::vec3 point{0.0f};
    CellCoord cell{};       // 资产 tile 格号（Terrain 组件坐标系，笔刷写入用）
    CellCoord worldCell{};  // 世界格号（tile.cell + gridOffset）
    EntityId terrainEntity{};
    float height = 0.0f;
};

// 地形流送参数（tile 驻留；与 TerrainLodConfig 同侧，随 TerrainSystem 保存）。
struct TerrainStreamConfig {
    int loadRadiusTiles = 3;    // 流送开：锚点世界格环 ≤ 此值 → 驻留
    int unloadRadiusTiles = 4;  // 流送开：超出此环且非脏/非 pin → 卸载（≥ loadRadius）
    int maxResidentTiles = 128; // 流送开：LRU 驻留上限
    int loadsPerFrame = 4;      // 流送开：每帧最多安装的 tile 装载数（预算）
};

class TerrainSystem {
public:
    struct TerrainStats {
        int residentTiles = 0;
        int totalTiles = 0;
        int terrainCount = 0;
        std::array<int, kTerrainLodLevelCount> lodCounts{0, 0, 0};
        std::map<int, int> ringTileCounts; // 相对当前锚点 cell 的切比雪夫环 → tile 数
        std::size_t totalVertices = 0;
        std::size_t totalIndices = 0;
        int pendingRebuilds = 0; // 待替换（含在途/待提交）
        int inFlightRebuilds = 0;
        int pendingLoads = 0; // 待装载/在途装载
        std::size_t submittedRebuilds = 0;
        std::size_t completedRebuilds = 0;
        std::size_t staleDrops = 0;
        std::size_t loadedTiles = 0;
        std::size_t unloadedTiles = 0;
        CellCoord anchorCell{};
    };

    TerrainSystem();
    ~TerrainSystem();

    TerrainSystem(const TerrainSystem&) = delete;
    TerrainSystem& operator=(const TerrainSystem&) = delete;

    // 绑定场景（scene 必须存活至 Unbind/析构；重复 Bind 先 Unbind）。
    void Bind(Scene& scene, ResourceManager* resources);
    // 兼容模式（R2.2 过渡 / 旧 selftest）：绑定世界宿主，tile 数据取自 WorldHost 地形通道，
    // 与 R2 前的 TerrainSystem 行为逐位一致。
    void Bind(WorldHost& host, Scene& scene, ResourceManager* resources);
    void Unbind();
    [[nodiscard]] bool IsBound() const noexcept;
    // 当前是否组件模式（Bind(Scene&) 绑定；旧 Bind(WorldHost&) 兼容模式返回 false）。
    [[nodiscard]] bool IsComponentMode() const noexcept;

    // 每帧驱动（主线程）：扫描地形组件 → 驻留调度 → chunk 实体 → LOD 选级/网格替换（预算）。
    // cameraPos 为世界位置（XZ → WorldToCell 作为锚点 cell）。
    void Update(float dt, const glm::vec3& cameraPos);

    // 标记该世界格 tile 与其 4 邻接驻留 tile 数据过期（下一帧后台重建）。
    void Invalidate(const CellCoord& worldCell);
    // 场景结构重建后调用（重新扫描组件；未保存脏 tile 留在资产缓存中随重挂恢复）。
    void OnSceneRebuilt();
    // 删除/移除地形实体前调用：销毁该地形的全部 chunk 内部实体（入队，需由调用方 Flush）、
    // 清驻留记录与绑定；资产缓存保留（撤销恢复时脏 tile 仍在）。非组件模式/未绑定为空操作。
    void RemoveTerrain(EntityId terrainEntity);
    // 撤销命令跨整场重载定位实体：按 Entity::uid 查地形实体（找不到返回 0 / 空句柄）。
    [[nodiscard]] u64 TerrainEntityUid(EntityId terrainEntity) const;
    [[nodiscard]] EntityId TerrainEntityByUid(u64 uid) const;

    // ---- Terrain 组件转发（运行态查询）----
    [[nodiscard]] bool SampleHeightFor(const Terrain& terrain, float x, float z,
                                       float& out) const;
    [[nodiscard]] bool IsTileResident(const Terrain& terrain, const CellCoord& tile) const;
    [[nodiscard]] const TerrainTileData* TileOf(const Terrain& terrain,
                                                const CellCoord& tile) const;
    // 跨全部已绑定地形组件查找命中 tile（驻留才命中）。
    [[nodiscard]] bool SampleHeight(float x, float z, float& out) const;

    // 内部渲染 chunk 实体查询（worldCell = tile.cell + gridOffset）。
    [[nodiscard]] EntityId ChunkEntityOf(const CellCoord& worldCell) const;
    // 兼容模式别名（旧格式 tile cell）：ChunkEntityOf(cell + gridOffset)。
    [[nodiscard]] EntityId TerrainEntityOf(const CellCoord& cell) const;

    // 组件模式编辑写入（撤销/重做/迁移）：按地形实体定位资产并写入 tile；
    // markDirty=true 时标资产脏并标记该 tile 网格过期。实体/资产/范围不合法返回 false。
    [[nodiscard]] bool WriteTile(EntityId terrainEntity, const CellCoord& tile,
                                 const TerrainTileData& data, bool markDirty = true);
    [[nodiscard]] TerrainDataAsset* AssetOf(EntityId terrainEntity);
    // 场景中某实体的 Terrain 组件（无则 nullptr；组件模式外总是 nullptr）。
    [[nodiscard]] Terrain* TerrainFor(EntityId terrainEntity);
    [[nodiscard]] const Terrain* TerrainFor(EntityId terrainEntity) const;

    // 为全部驻留 chunk 挂接/刷新静态凹三角网格 Collider3D（全分辨率，世界坐标；沿用 M17.5）。
    int SyncTerrainColliders();

    // ---- 配置 ----
    void SetConfig(const TerrainLodConfig& config);
    [[nodiscard]] const TerrainLodConfig& Config() const noexcept;
    void SetForceLod0(bool force);
    void SetStreamConfig(const TerrainStreamConfig& config);
    [[nodiscard]] const TerrainStreamConfig& StreamConfig() const noexcept;
    void SetStreamingEnabled(bool enabled);
    [[nodiscard]] bool IsStreamingEnabled() const noexcept;

    [[nodiscard]] const TerrainStats& Stats() const noexcept;
    [[nodiscard]] bool IsSettled() const noexcept;

    // ---- 编辑入口（活动地形 = 当前笔刷目标 Terrain 组件实体）----
    void SetActiveTerrain(EntityId entity);
    [[nodiscard]] EntityId ActiveTerrainEntity() const;
    [[nodiscard]] Terrain* ActiveTerrain();
    [[nodiscard]] const Terrain* ActiveTerrain() const;
    [[nodiscard]] TerrainDataAsset* ActiveAsset();
    [[nodiscard]] bool IsActiveTileResident(const CellCoord& tile) const;
    [[nodiscard]] const TerrainTileData* ActiveTile(const CellCoord& tile) const;
    [[nodiscard]] TerrainTileData* EditActiveTile(const CellCoord& tile); // 标脏
    // 活动地形某 tile 数据被替换（如材质层应用）后：重同步材质 + 标脏 + Invalidate。
    void NotifyActiveTileReplaced(const CellCoord& tile);
    void SetStrokePins(const std::vector<CellCoord>& tiles);
    [[nodiscard]] const std::vector<CellCoord>& StrokePins() const;

    // ---- 指定地形实体的编辑入口（多地形并存时笔刷按命中实体定位，不依赖活动地形）----
    [[nodiscard]] bool IsTileResidentFor(EntityId terrainEntity, const CellCoord& tile) const;
    [[nodiscard]] const TerrainTileData* TileFor(EntityId terrainEntity,
                                                 const CellCoord& tile) const;
    [[nodiscard]] TerrainTileData* EditTileFor(EntityId terrainEntity, const CellCoord& tile);
    void MarkTileDirtyFor(EntityId terrainEntity, const CellCoord& tile);
    void GatherBrushCellsFor(EntityId terrainEntity, float cx, float cz, float radius,
                             std::vector<CellCoord>& outResident,
                             std::vector<CellCoord>& outMissing) const;

    // 笔刷射线：遍历驻留 chunk 三角形精确求交（最近命中；out.cell = 资产 tile 格号）。
    [[nodiscard]] bool Raycast(const glm::vec3& origin, const glm::vec3& dir,
                               TerrainRayHit& out) const;
    // 收集笔刷半径内「有顶点落入」的全部 tile（含边界邻）：
    // 已驻留且在地形范围内的放 outResident，其余（未驻留/越界无数据）放 outMissing；
    // 两者均按资产格号 (y,x) 排序。无活动地形时两者为空。
    void GatherBrushCells(float cx, float cz, float radius,
                          std::vector<CellCoord>& outResident,
                          std::vector<CellCoord>& outMissing) const;

    // 保存全部已绑定地形的脏 tile（只写脏 bin）；无脏返回 true。
    bool SaveDirtyAssets(std::string* error = nullptr);
    [[nodiscard]] int DirtyTileCount() const;

    // 已绑定地形数量 / 资产路径（诊断用）。
    [[nodiscard]] std::size_t TerrainCount() const;
    [[nodiscard]] std::size_t TestOnlyJobCount() const; // 自测：worker 队列/完成队列深度

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace gs
