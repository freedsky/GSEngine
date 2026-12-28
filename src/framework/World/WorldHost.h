#pragma once

// ---- WorldHost（M16.2 流送核心的唯一胶水层）---------------------------------
// 持有 WorldIndex / StreamScheduler / CellIO + Scene&；调度器不认识 Scene，
// 本层是唯一把「已解码的 cell 包」变成「场景实体」与反向销毁的地方。
//
// 每帧 Update(anchor, dt) 时序（计划书 §3.3）：
//   1 收割: CellIO.Pump() → PushIoResult（调度器在 Update 内按 packagesPerFrame 收割）
//   2 驱动: StreamScheduler.Update(anchor, dt) → SubmitQueue / MountQueue / UnmountQueue
//   3 提交: SubmitQueue → CellIO.Submit(resolve 包路径)
//   4 卸载: UnmountQueue → 销毁 cell 根子树 → NotifyUnmounted（立即 FlushPendingDestroy）
//   5 挂载: 预算内（entitiesPerFrame / gpuResourcesPerFrame）按距离序挂载 Decoded cell：
//      建议一个 cell 根实体（tag = "world_cell"，恒在原点、不改变子实体 local 坐标语义）→
//      ENTITIES 段实体按 CREATE 序分帧挂载（保留 _uid；片段内父子二次绑定；
//      顶层实体与片段外父挂到 cell 根）→ NotifyMounted。
//      预算耗尽则留在 Mounting，下帧续作（六态之 Mounting 的意义）。
//   - M16.3 TERRAIN 段：每 cell 至多一块地形 patch → `MakeTerrainPatchMeshData` →
//     `Mesh::Create`（扣 1 GPU 预算）+ 1 个地形子实体（tag="world_terrain"、uid=0，
//     不进 ENTITIES 段），挂到 cell 根；卸载时随 cell 一起销毁并释放网格。
//
// 口径（与 log/地形世界分块和流送处理.md 对应）：
//   - cell 根实体与地形子实体不计入 ENTITIES 段；卸载时整棵子树随根销毁；
//     二者 uid 恒 0（不占 uid 空间，避免与包内实体 _uid 冲突）；
//   - GPU 资源预算：TERRAIN patch 网格 1 个；ENTITIES 实体带 SpriteRenderer 或
//     MeshRenderer 各计 1 个（真实模型/贴图上传由 ResourceBinder/ModelCache 承担，本期按引用计 1）；
//     挂载后的图元网格与资源回填由宿主在 Open 时传入的 ResourceManager*（可空）完成；
//   - 播放期冻结（SetFrozen）：Update 直接返回，不提交/不收割/不挂载/不卸载；
//   - 脏 cell（MarkDirty）：置 dirty 表并把调度器对应 cell 置 pinned（不卸载、始终为目标）；
//     M16.4：Save() 只重写脏 cell（及归属变化涉及 cell）的 ENTITIES 段，未脏包不动；保存清脏。
//     自动脏追踪（SyncAfterEdit）比对场景实体与上次快照：新增/删除/组件字段/移动跨 cell
//     把受影响 cell 标脏并常驻；选中实体通过 SyncSelectionPins 额外 pin（不标脏）。
//   - OnSceneRebuilt（M16.4）：结构撤销/重做、播放停止等整场重载（实体 id 重排）后，
//     按当前场景中的 cell 根/地形子实体/普通实体重新认领运行态，重挂地形网格，通知调度器
//     认领已挂载 cell / 回退缺失 cell；脏表、选中 pin 与未保存修改保持不回退。

#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/World/StreamScheduler.h"
#include "foundation/World/WorldIndex.h"
#include "framework/Entity.h"

namespace gs {

class AssetManifest;
class ResourceManager;
class Scene;

class WorldHost {
public:
    // 已挂载（含挂载中）cell 的运行态信息（诊断/测试用）。
    struct MountedCell {
        CellCoord coord{};
        EntityId rootId{};
        u32 entityCount = 0; // 含 cell 根；Mounting 中途为当前已挂载数
    };

    explicit WorldHost(StreamConfig streamConfig = {}, int ioWorkers = 2);
    ~WorldHost();

    WorldHost(const WorldHost&) = delete;
    WorldHost& operator=(const WorldHost&) = delete;

    // 打开世界：读 .world 清单 → 重设调度器世界与 CellIO。失败（读不到/坏清单）返回 false
    // 且保持未打开状态；成功返回 true（不立即加载，等待 Update 按锚点流送）。
    // scene 必须在 WorldHost 存活期间保持有效（宿主保证生命周期）。
    // resources 可空（无窗口测试）：非空时挂载后的实体会回填图元网格/贴图/模型与地形贴图。
    [[nodiscard]] bool Open(const std::string& worldPath, Scene& scene,
                            ResourceManager* resources = nullptr,
                            const AssetManifest* manifest = nullptr);

    // 关闭世界：销毁全部已挂载 cell 实体（FlushPendingDestroy）、join CellIO worker、
    // 清空调度器/索引/脏表。幂等。
    void Close();
    [[nodiscard]] bool IsOpen() const noexcept;

    [[nodiscard]] const WorldIndex& Index() const noexcept;
    [[nodiscard]] const StreamConfig& Config() const noexcept;

    // 运行中调参（立即作用于调度器；预算/半径按下一次 Update 生效）。
    void SetConfig(const StreamConfig& config);

    [[nodiscard]] StreamScheduler& Scheduler() noexcept;
    [[nodiscard]] const StreamScheduler& Scheduler() const noexcept;

    // 每帧驱动（编辑器 OnUpdate 调用；未打开/冻结时为空操作）。anchor 为世界空间位置。
    void Update(const glm::vec3& anchor, float dt);

    // 播放期冻结：true 时 Update 为空操作（IO 在途结果留在 CellIO 完成队列，解冻后收割）。
    void SetFrozen(bool frozen);
    [[nodiscard]] bool IsFrozen() const noexcept;

    // 脏 cell（M16.4 保存回写用）：记录 dirty 并置 pinned（常驻不卸载）。
    void MarkDirty(const CellCoord& coord);
    [[nodiscard]] bool IsDirty(const CellCoord& coord) const noexcept;
    // 当前脏 cell（按 (y,x) 排序）与调度器常驻状态（诊断/测试/世界命令用）。
    [[nodiscard]] std::vector<CellCoord> DirtyCells() const;
    [[nodiscard]] bool IsCellPinned(const CellCoord& coord) const noexcept;

    // M16.4：保存回写——把所有脏 cell（含实体归属变化涉及 cell）的 ENTITIES 段按当前场景
    // 重新序列化写回 .gsc，保留其他段（TERRAIN 等）原字节；未脏 cell 不读不写。
    // 实体按当前世界中心/父子整树重算所属 cell；需要时把新 cell 条目加入清单并写包。
    // 成功后清空脏表（选中 pin 保留）；失败返回 false 且脏表保留。
    [[nodiscard]] bool Save(std::string* error = nullptr);

    // M16.4：自动脏追踪——比对场景普通实体与上次快照（新增/删除/内容或归属变化→标脏；
    // 父子跨 cell 移动→旧/新 cell 都标脏）。同时检测场景是否被整场重载（结构撤销/播放
    // 停止等）：是则先走 OnSceneRebuilt。返回本帧是否有变更（诊断/测试用）。
    bool SyncAfterEdit();

    // M16.4：选中实体所在 cell 常驻（pin）但不标脏；取消选中且非脏时自动解除。
    void SyncSelectionPins(const std::vector<EntityId>& selected);

    // M16.4：整场重载后的重挂钩子（显式入口；Update 与 SyncAfterEdit 也会自动检测）。
    void OnSceneRebuilt();

    [[nodiscard]] const StreamStats& Stats() const noexcept;

    // 当前由 WorldHost 持有运行态（已挂载或挂载中）的 cell 列表（按 (y,x) 排序）。
    [[nodiscard]] std::vector<MountedCell> MountedCells() const;
    // 场景内由 WorldHost 挂载的实体总数（各 cell 根 + 子实体，含挂载中已创建部分）。
    [[nodiscard]] usize MountedEntityCount() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace gs
