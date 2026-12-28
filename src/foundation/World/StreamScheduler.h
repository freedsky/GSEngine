#pragma once

// ---- StreamScheduler（M16.2 流送核心：cell 六态状态机 + 迟滞环 + 三预算）----
// 纯 CPU、不依赖 Scene / 图形后端：喂锚点与 dt，吐出本帧的 IO 提交队列、
// 待挂载队列、待卸载队列与统计。文件 IO 由 CellIO 负责（结果经 PushIoResult 回传），
// 实体创建/销毁由 WorldHost 负责（经 BeginMount / NotifyMounted / NotifyUnmounted 确认）。
//
// 六态（log §0 修订 #1）：
//   Unloaded ──(目标环内)──→ IoInFlight ──(结果 ok)──→ Decoded ──(宿主 BeginMount)──→ Mounting
//      ↑                        │                         │                              │
//      │                        ├─(失败/远离)─→ Unloaded  │(远离卸载环)                   │(完成)
//      │                        │                         ↓                              ↓
//      └──────(宿主 NotifyUnmounted)─── Unloading ←──(超出卸载环且过延迟 / 挂载中远离)── Mounted
//
// 关键规则：
//   - 目标环：切比雪夫距离 ≤ loadRadius；迟滞带 loadRadius < dist ≤ unloadRadius 保活不卸载；
//   - 卸载：Mounted 超出 unloadRadius 连续 unloadDelaySec 才转 Unloading（回环内清零计时）；
//     被 SetPinned 的 cell（脏 cell）不计卸载延迟、不卸载，且始终视为目标（即使在远处未加载）；
//   - 失败：IO/解析失败回落 Unloaded + retryDelaySec 冷却；挂载失败由宿主 NotifyMountFailed 同理；
//   - 预算：packagesPerFrame=每帧最多收割的 IO 结果数；entitiesPerFrame / gpuResourcesPerFrame
//     由宿主通过 Remaining*Budget 查询、TryConsumeMountBudget 扣减（每次 Update 重置，峰值入统计）；
//   - SubmitQueue 是本帧新进入 IoInFlight 的 cell，宿主必须在 Update 后当帧提交 CellIO；
//   - MountQueue 每帧重建：Decoded 且在目标（环内或 pinned）的 cell，按 (环距离, y, x) 排序；
//   - UnmountQueue 每帧重建：所有处于 Unloading 的 cell（宿主确认前会持续出现），按 (y, x) 排序。

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/WorldIndex.h"

namespace gs {

enum class CellState : u8 {
    Unloaded = 0,
    IoInFlight = 1,
    Decoded = 2,
    Mounting = 3,
    Mounted = 4,
    Unloading = 5,
};

inline constexpr usize kCellStateCount = 6;

[[nodiscard]] constexpr const char* CellStateName(CellState state) noexcept {
    switch (state) {
        case CellState::Unloaded: return "Unloaded";
        case CellState::IoInFlight: return "IoInFlight";
        case CellState::Decoded: return "Decoded";
        case CellState::Mounting: return "Mounting";
        case CellState::Mounted: return "Mounted";
        case CellState::Unloading: return "Unloading";
    }
    return "Unknown";
}

struct StreamBudget {
    int entitiesPerFrame = 256;   // 每帧最多挂载的实体数（含 cell 根）
    int gpuResourcesPerFrame = 64; // 每帧最多新建的 GPU 资源数
    int packagesPerFrame = 8;     // 每帧最多收割的已解码包数
};

struct StreamConfig {
    int loadRadius = 3;        // 加载环半径（切比雪夫，含）
    int unloadRadius = 4;      // 卸载环半径（> loadRadius 形成迟滞带）
    float unloadDelaySec = 1.5f; // 超出卸载环后延迟卸载秒数
    float retryDelaySec = 1.0f;  // IO/解析/挂载失败后的重试冷却秒数
    StreamBudget budget;
};

struct StreamStats {
    u64 frame = 0;
    CellCoord anchorCell{};

    int cellCount = 0;
    int stateCounts[kCellStateCount] = {};
    int submitQueue = 0;   // 本帧新进入 IoInFlight 的 cell 数（Update 时刷新）
    int mountQueue = 0;    // 本帧 Decoded 待挂载 cell 数（Update 时刷新）
    int unmountQueue = 0;  // 当前 Unloading cell 数（宿主确认后实时减少）
    int pendingIoResults = 0; // 已回传、待按 packagesPerFrame 收割的结果数

    // 本帧计数（每次 Update 归零；Update 后宿主扣减预算时累加）
    int packagesHarvestedThisFrame = 0;
    int entitiesMountedThisFrame = 0;
    int gpuResourcesThisFrame = 0;

    // 峰值帧
    int peakPackagesHarvestedPerFrame = 0;
    int peakEntitiesMountedPerFrame = 0;
    int peakGpuResourcesPerFrame = 0;

    // 累计
    u64 totalSubmitted = 0;
    u64 totalDecoded = 0;
    u64 totalIoFailed = 0;
    u64 totalMountFailed = 0;
    u64 totalMounted = 0;
    u64 totalUnmounted = 0;
};

struct CellStatus {
    CellCoord coord{};
    CellState state = CellState::Unloaded;
    bool pinned = false;
    int ringDistance = 0;
    float unloadTimer = 0.0f;
    float retryCooldown = 0.0f;
};

class StreamScheduler {
public:
    StreamScheduler() = default;
    explicit StreamScheduler(const StreamConfig& config);

    // 更新配置（非法值钳制 + WARN：loadRadius<0→0；unloadRadius<loadRadius→=loadRadius；
    // 延迟<0/NaN→默认；三预算<1→1）。
    void SetConfig(const StreamConfig& config);
    [[nodiscard]] const StreamConfig& Config() const noexcept { return m_Config; }

    // 重设世界：所有 cell → Unloaded，清空队列/缓存包/统计（保留配置）。
    // 调用前宿主应先销毁已挂载实体（SetWorld 会丢弃缓存包）。
    void SetWorld(const WorldIndex& index);
    void Reset();
    [[nodiscard]] bool HasWorld() const noexcept { return !m_Cells.empty(); }

    // 每帧驱动（纯 CPU）：推进计时器、按 packagesPerFrame 收割 IO 结果、计算目标环、
    // 生成 submit 队列、更新卸载延迟与 unmount 队列、刷新统计。
    void Update(const glm::vec3& anchor, float dt);

    // CellIO 回传（主线程、非阻塞）：结果入待收割队列，由下一次 Update 按预算处理；
    // coord 不在世界内或当前不是 IoInFlight 的结果被忽略（过期/重复）。
    void PushIoResult(CellCoord coord, bool ok, CellPackage&& package, std::string error = {});

    [[nodiscard]] const std::vector<CellCoord>& SubmitQueue() const noexcept {
        return m_SubmitQueue;
    }
    [[nodiscard]] const std::vector<CellCoord>& MountQueue() const noexcept {
        return m_MountQueue;
    }
    [[nodiscard]] const std::vector<CellCoord>& UnmountQueue() const noexcept {
        return m_UnmountQueue;
    }

    [[nodiscard]] CellState StateOf(const CellCoord& coord) const noexcept;
    // 已解码/挂载中/已挂载 cell 的包数据；其余状态返回 nullptr。
    [[nodiscard]] const CellPackage* PackageOf(const CellCoord& coord) const noexcept;
    // 完整状态快照（按 (y,x) 规范排序，供世界面板/测试）。
    [[nodiscard]] std::vector<CellStatus> SnapshotCells() const;

    // 宿主挂载流转：
    //   BeginMount: Decoded → Mounting（需要已持有包）；
    //   NotifyMounted: Mounting → Mounted；
    //   NotifyUnmounted: Unloading → Unloaded（释放包，清冷却）；
    //   NotifyMountFailed: Mounting → Unloaded（释放包，进入 retryDelay 冷却）。
    bool BeginMount(CellCoord coord);
    bool NotifyMounted(CellCoord coord);
    bool NotifyUnmounted(CellCoord coord);
    bool NotifyMountFailed(CellCoord coord);

    // 预算记账（宿主消费前查询/扣减；每次 Update 重置本帧计数）。
    [[nodiscard]] int RemainingEntityBudget() const noexcept;
    [[nodiscard]] int RemainingGpuBudget() const noexcept;
    bool TryConsumeMountBudget(int entities, int gpuResources) noexcept;

    // 固定常驻（脏 cell）：pinned 时不计卸载延迟、不进入 Unloading。
    void SetPinned(CellCoord coord, bool pinned);
    [[nodiscard]] bool IsPinned(const CellCoord& coord) const noexcept;

    // M16.4：场景整场重载（结构撤销 / 播放停止）后的状态认领：
    //   - AdoptMounted：把 cell 直接置为 Mounted 并替换缓存包（场景中已由快照还原实体）；
    //     不改 pinned，清卸载/重试计时；
    //   - ForceUnloaded：强制回落 Unloaded 并释放缓存包（快照中已没有该 cell 的实体）；
    //     保留 pinned（脏 cell 下一次 Update 会重新成为目标并重新加载）。
    bool AdoptMounted(CellCoord coord, CellPackage package);
    bool ForceUnloaded(CellCoord coord);

    [[nodiscard]] const StreamStats& Stats() const noexcept { return m_Stats; }

private:
    struct Entry {
        CellState state = CellState::Unloaded;
        CellPackage package;
        bool hasPackage = false;
        bool pinned = false;
        float unloadTimer = 0.0f;
        float retryCooldown = 0.0f;
    };
    struct PendingIo {
        CellCoord coord{};
        bool ok = false;
        CellPackage package;
        std::string error;
    };

    [[nodiscard]] Entry* FindEntry(const CellCoord& coord) noexcept;
    [[nodiscard]] const Entry* FindEntry(const CellCoord& coord) const noexcept;
    void RefreshStats();

    StreamConfig m_Config;
    std::vector<CellCoord> m_Coords; // 规范排序的坐标表
    std::unordered_map<CellCoord, Entry, CellCoordHash> m_Cells;
    std::deque<PendingIo> m_PendingIo;
    std::vector<CellCoord> m_SubmitQueue;
    std::vector<CellCoord> m_MountQueue;
    std::vector<CellCoord> m_UnmountQueue;
    CellCoord m_AnchorCell{};
    StreamStats m_Stats;
};

} // namespace gs
