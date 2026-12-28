#include "editor/core/WorldReport.h"

#include <format>

#include "framework/World/WorldHost.h"

namespace gs::editor {

std::vector<std::string> FormatWorldStreamReport(const gs::WorldHost& host) {
    const gs::StreamConfig& cfg = host.Config();
    const gs::StreamStats& st = host.Stats();

    int pinnedCount = 0;
    for (const gs::CellStatus& cell : host.Scheduler().SnapshotCells()) {
        if (cell.pinned) {
            ++pinnedCount;
        }
    }

    std::vector<std::string> lines;
    lines.reserve(4);
    lines.push_back(std::format(
        "世界流送: {} | 锚点 cell ({},{}) | 帧 {} | 配置 环 {}/{} 延迟 {:.2f}s 预算 实体 {}/GPU {}/包 {} | {}",
        host.Index().name, st.anchorCell.x, st.anchorCell.y, st.frame, cfg.loadRadius,
        cfg.unloadRadius, cfg.unloadDelaySec, cfg.budget.entitiesPerFrame,
        cfg.budget.gpuResourcesPerFrame, cfg.budget.packagesPerFrame,
        host.IsFrozen() ? "已冻结" : "运行中"));
    lines.push_back(std::format(
        "  cell {}: 未加载 {} | 读包 {} | 已解码 {} | 挂载中 {} | 已挂载 {} | 卸载中 {} | 常驻 {} | 脏 {}",
        st.cellCount, st.stateCounts[static_cast<int>(gs::CellState::Unloaded)],
        st.stateCounts[static_cast<int>(gs::CellState::IoInFlight)],
        st.stateCounts[static_cast<int>(gs::CellState::Decoded)],
        st.stateCounts[static_cast<int>(gs::CellState::Mounting)],
        st.stateCounts[static_cast<int>(gs::CellState::Mounted)],
        st.stateCounts[static_cast<int>(gs::CellState::Unloading)], pinnedCount,
        host.DirtyCells().size()));
    lines.push_back(std::format(
        "  队列: 提交 {} | 待挂载 {} | 待卸载 {} | 待收包 {} | 本帧: 收包 {} 实体 {} GPU {} | 峰值: 收包 {} 实体 {} GPU {}",
        st.submitQueue, st.mountQueue, st.unmountQueue, st.pendingIoResults,
        st.packagesHarvestedThisFrame, st.entitiesMountedThisFrame, st.gpuResourcesThisFrame,
        st.peakPackagesHarvestedPerFrame, st.peakEntitiesMountedPerFrame,
        st.peakGpuResourcesPerFrame));
    lines.push_back(std::format(
        "  累计: 提交 {} | 解码 {} | 挂载 {} | 卸载 {} | IO失败 {} | 挂载失败 {} | 运行态: cell {} 实体 {}",
        st.totalSubmitted, st.totalDecoded, st.totalMounted, st.totalUnmounted, st.totalIoFailed,
        st.totalMountFailed, host.MountedCells().size(), host.MountedEntityCount()));
    return lines;
}

} // namespace gs::editor
