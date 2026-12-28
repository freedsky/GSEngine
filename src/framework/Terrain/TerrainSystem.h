#pragma once

// ---- TerrainSystem（M17.2 地形 LOD 运行态：后台重建 → 预算内替换）--------------
// 面向世界编辑模式与 rendercheck/worldwalk：
//   - Bind 到 WorldHost/Scene：每帧 Update 读取驻留地形 cell 列表与 tile 数据，
//     按 2×2 chunk 组级 min-ring 选级（TerrainLodConfig 可运行时调整；forceLod0 强制 LOD0）；
//   - 网格生成在后台 worker 线程执行（BuildTerrainMesh 纯 CPU，不碰图形后端）；
//     主线程每帧最多收割/替换 maxUploadsPerFrame 个结果（预算），过期结果（cell 卸载、
//     Invalidate 改变数据代次、目标级/裙边掩码已变）直接丢弃不替换；
//   - 裙边只为与相邻驻留 tile 存在 LOD 级差的边生成（按边掩码）；全 LOD0 场景无裙边，
//     与 M17.1 网格逐位一致（默认 world_demo 哈希不漂移）；
//   - Invalidate(cell) 使该 cell 与 4 邻接驻留 cell 的数据代次 +1，下一帧后台重建；
//   - WorldHost 只增接口：TerrainCells / TerrainEntityOf / ReplaceTerrainMesh（不改 tile 数据/脏表）；
//   - Stats 暴露驻留网格数、各 LOD 计数、按环分布 tile 数、顶点/索引合计与在途/待重建/丢弃计数；
//     IsSettled() = 无待重建且 worker 队列/完成队列为空（rendercheck 以此等待收敛）。
//
// 主线程约束：Bind/Unbind/Update/Invalidate/SampleHeight/TerrainEntityOf/SetConfig 只在主线程调用。

#include <array>
#include <cstddef>
#include <map>
#include <memory>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/World/WorldLayout.h"
#include "foundation/Terrain/TerrainLod.h"
#include "framework/Entity.h"

namespace gs {

class ResourceManager;
class Scene;
class WorldHost;

class TerrainSystem {
public:
    struct TerrainStats {
        int residentTiles = 0;
        std::array<int, kTerrainLodLevelCount> lodCounts{0, 0, 0};
        std::map<int, int> ringTileCounts; // 相对当前锚点 cell 的切比雪夫环 → tile 数
        std::size_t totalVertices = 0;
        std::size_t totalIndices = 0;
        int pendingRebuilds = 0; // 待替换（含在途/待提交）
        int inFlightRebuilds = 0;
        std::size_t submittedRebuilds = 0; // 累计提交后台重建
        std::size_t completedRebuilds = 0; // 累计成功替换到宿主
        std::size_t staleDrops = 0;        // 累计丢弃的过期结果
        CellCoord anchorCell{};
    };

    TerrainSystem();
    ~TerrainSystem();

    TerrainSystem(const TerrainSystem&) = delete;
    TerrainSystem& operator=(const TerrainSystem&) = delete;

    // 绑定世界宿主（host 必须存活至 Unbind/析构；重复 Bind 先 Unbind）。
    void Bind(WorldHost& host, Scene& scene, ResourceManager* resources);
    void Unbind();
    [[nodiscard]] bool IsBound() const noexcept;

    // 每帧驱动（主线程）：更新锚点/目标 LOD、收割预算内结果、提交缺失重建、刷新统计。
    // cameraPos 为世界位置（XZ → WorldToCell 作为锚点 cell）。
    void Update(float dt, const glm::vec3& cameraPos);

    // 标记该 cell 与 4 邻接驻留 cell 的网格数据过期（下一帧后台重建）。
    void Invalidate(const CellCoord& cell);

    // M17.3 场景结构重建（OnSceneRebuilt）后的运行态认领：按当前驻留地形 cell 清理/补齐
    // states，保留已有 applied 级/数据代次（不额外触发重建）。Bind 时会注册为 WorldHost 重建钩子。
    void OnSceneRebuilt();

    // 高度查询：使用锚点/驻留 tile 双线性插值（未驻留/域外返回 false）。
    [[nodiscard]] bool SampleHeight(float x, float z, float& out) const;
    // 地形子实体查询。
    [[nodiscard]] EntityId TerrainEntityOf(const CellCoord& cell) const;

    // M17.5：为全部驻留地形实体挂接/刷新静态凹三角网格 Collider3D（ConcaveMesh，
    // 全分辨率 17×17 顶点 / 512 三角形，世界坐标）。幂等：已有同数据 collider 不重写；
    // 仅影响当前驻留 tile，不写入场景快照（由播放入口在快照后调用，停止时随快照还原清除）。
    // 返回已同步的地形实体数（未 Bind / 无驻留地形返回 0）。
    int SyncTerrainColliders();

    // 运行时配置（阈值/裙边/强制 LOD0/每帧替换预算）；下一次 Update 生效。
    void SetConfig(const TerrainLodConfig& config);
    [[nodiscard]] const TerrainLodConfig& Config() const noexcept;
    void SetForceLod0(bool force);

    [[nodiscard]] const TerrainStats& Stats() const noexcept;
    [[nodiscard]] bool IsSettled() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace gs
