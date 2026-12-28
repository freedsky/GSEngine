#include "foundation/World/StreamScheduler.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "core/Log.h"

namespace gs {
namespace {

StreamConfig SanitizeConfig(const StreamConfig& input) {
    StreamConfig out = input;
    if (out.loadRadius < 0) {
        GS_LOG_WARN("流送配置: loadRadius={} 非法，钳制为 0", out.loadRadius);
        out.loadRadius = 0;
    }
    if (out.unloadRadius < out.loadRadius) {
        GS_LOG_WARN("流送配置: unloadRadius={} < loadRadius={}，钳制为 loadRadius（无迟滞带）",
                    out.unloadRadius, out.loadRadius);
        out.unloadRadius = out.loadRadius;
    }
    if (!std::isfinite(out.unloadDelaySec) || out.unloadDelaySec < 0.0f) {
        GS_LOG_WARN("流送配置: unloadDelaySec={} 非法，回落默认 1.5", out.unloadDelaySec);
        out.unloadDelaySec = 1.5f;
    }
    if (!std::isfinite(out.retryDelaySec) || out.retryDelaySec < 0.0f) {
        GS_LOG_WARN("流送配置: retryDelaySec={} 非法，回落默认 1.0", out.retryDelaySec);
        out.retryDelaySec = 1.0f;
    }
    if (out.budget.entitiesPerFrame < 1) {
        GS_LOG_WARN("流送配置: entitiesPerFrame={} 非法，钳制为 1", out.budget.entitiesPerFrame);
        out.budget.entitiesPerFrame = 1;
    }
    if (out.budget.gpuResourcesPerFrame < 1) {
        GS_LOG_WARN("流送配置: gpuResourcesPerFrame={} 非法，钳制为 1",
                    out.budget.gpuResourcesPerFrame);
        out.budget.gpuResourcesPerFrame = 1;
    }
    if (out.budget.packagesPerFrame < 1) {
        GS_LOG_WARN("流送配置: packagesPerFrame={} 非法，钳制为 1", out.budget.packagesPerFrame);
        out.budget.packagesPerFrame = 1;
    }
    return out;
}

} // namespace

StreamScheduler::StreamScheduler(const StreamConfig& config) { m_Config = SanitizeConfig(config); }

void StreamScheduler::SetConfig(const StreamConfig& config) {
    m_Config = SanitizeConfig(config);
}

void StreamScheduler::SetWorld(const WorldIndex& index) {
    m_Coords.clear();
    m_Cells.clear();
    m_PendingIo.clear();
    m_SubmitQueue.clear();
    m_MountQueue.clear();
    m_UnmountQueue.clear();
    m_AnchorCell = CellCoord{};
    m_Stats = StreamStats{};

    m_Coords.reserve(index.cells.size());
    for (const WorldCellEntry& cell : index.cells) {
        m_Coords.push_back(cell.coord);
    }
    // 规范排序 + 去重（手搭的索引可能重复/乱序；以 (y,x) 为唯一遍历顺序）。
    std::sort(m_Coords.begin(), m_Coords.end());
    m_Coords.erase(std::unique(m_Coords.begin(), m_Coords.end()), m_Coords.end());
    m_Cells.reserve(m_Coords.size());
    for (const CellCoord& coord : m_Coords) {
        m_Cells.emplace(coord, Entry{});
    }
    RefreshStats();
}

void StreamScheduler::Reset() {
    m_Coords.clear();
    m_Cells.clear();
    m_PendingIo.clear();
    m_SubmitQueue.clear();
    m_MountQueue.clear();
    m_UnmountQueue.clear();
    m_AnchorCell = CellCoord{};
    m_Stats = StreamStats{};
}

StreamScheduler::Entry* StreamScheduler::FindEntry(const CellCoord& coord) noexcept {
    const auto it = m_Cells.find(coord);
    return it == m_Cells.end() ? nullptr : &it->second;
}

const StreamScheduler::Entry* StreamScheduler::FindEntry(const CellCoord& coord) const noexcept {
    const auto it = m_Cells.find(coord);
    return it == m_Cells.end() ? nullptr : &it->second;
}

void StreamScheduler::RefreshStats() {
    m_Stats.cellCount = static_cast<int>(m_Coords.size());
    for (int& count : m_Stats.stateCounts) {
        count = 0;
    }
    for (const CellCoord& coord : m_Coords) {
        const auto it = m_Cells.find(coord);
        if (it == m_Cells.end()) {
            continue;
        }
        const int idx = static_cast<int>(it->second.state);
        if (idx >= 0 && idx < static_cast<int>(kCellStateCount)) {
            ++m_Stats.stateCounts[idx];
        }
    }
    m_Stats.submitQueue = static_cast<int>(m_SubmitQueue.size());
    m_Stats.mountQueue = static_cast<int>(m_MountQueue.size());
    m_Stats.unmountQueue = static_cast<int>(m_UnmountQueue.size());
    m_Stats.pendingIoResults = static_cast<int>(m_PendingIo.size());
    m_Stats.anchorCell = m_AnchorCell;
}

void StreamScheduler::Update(const glm::vec3& anchor, float dt) {
    if (!std::isfinite(dt) || dt < 0.0f) {
        dt = 0.0f;
    }
    ++m_Stats.frame;
    m_Stats.entitiesMountedThisFrame = 0;
    m_Stats.gpuResourcesThisFrame = 0;
    m_Stats.packagesHarvestedThisFrame = 0;
    m_SubmitQueue.clear();
    m_MountQueue.clear();
    m_UnmountQueue.clear();

    m_AnchorCell = WorldToCell(anchor);
    m_Stats.anchorCell = m_AnchorCell;

    // 0) 冷却计时推进（失败后等待重试）。
    for (const CellCoord& coord : m_Coords) {
        Entry* entry = FindEntry(coord);
        if (entry != nullptr && entry->retryCooldown > 0.0f) {
            entry->retryCooldown = std::max(0.0f, entry->retryCooldown - dt);
        }
    }

    // 1) 按 packagesPerFrame 收割已回传的 IO 结果（FIFO）。
    int harvested = 0;
    while (!m_PendingIo.empty() && harvested < m_Config.budget.packagesPerFrame) {
        PendingIo pending = std::move(m_PendingIo.front());
        m_PendingIo.pop_front();
        ++harvested;
        Entry* entry = FindEntry(pending.coord);
        if (entry == nullptr || entry->state != CellState::IoInFlight) {
            continue; // 过期/重复结果（世界已重设等），直接丢弃
        }
        const int dist = CellRingDistance(m_AnchorCell, pending.coord);
        if (!pending.ok) {
            entry->state = CellState::Unloaded;
            entry->package = CellPackage{};
            entry->hasPackage = false;
            entry->unloadTimer = 0.0f;
            entry->retryCooldown = m_Config.retryDelaySec;
            ++m_Stats.totalIoFailed;
            GS_LOG_WARN("流送: cell ({},{}) 包加载失败{}（{:.2f}s 后重试）", pending.coord.x,
                        pending.coord.y,
                        pending.error.empty() ? std::string{} : "：" + pending.error,
                        entry->retryCooldown);
        } else if (!entry->pinned && dist > m_Config.unloadRadius) {
            // 在途期间锚点远去（瞬移）：结果作废，回落 Unloaded（不算失败、无冷却）。
            // pinned cell 是常驻目标，即使在远处也照常解码保留。
            entry->state = CellState::Unloaded;
            entry->package = CellPackage{};
            entry->hasPackage = false;
            entry->unloadTimer = 0.0f;
        } else {
            entry->state = CellState::Decoded;
            entry->package = std::move(pending.package);
            entry->hasPackage = true;
            entry->unloadTimer = 0.0f;
            ++m_Stats.totalDecoded;
        }
    }
    m_Stats.packagesHarvestedThisFrame = harvested;
    m_Stats.peakPackagesHarvestedPerFrame =
        std::max(m_Stats.peakPackagesHarvestedPerFrame, harvested);

    // 2) 目标环与状态推进。
    for (const CellCoord& coord : m_Coords) {
        Entry* entry = FindEntry(coord);
        if (entry == nullptr) {
            continue;
        }
        const int dist = CellRingDistance(m_AnchorCell, coord);
        const bool inTarget = dist <= m_Config.loadRadius || entry->pinned;
        const bool beyondUnload = !entry->pinned && dist > m_Config.unloadRadius;

        switch (entry->state) {
            case CellState::Unloaded:
                if (inTarget && entry->retryCooldown <= 0.0f) {
                    entry->state = CellState::IoInFlight;
                    m_SubmitQueue.push_back(coord);
                    ++m_Stats.totalSubmitted;
                }
                break;
            case CellState::IoInFlight:
                // 等待结果；结果在收割时按当时锚点判定作废/解码。
                break;
            case CellState::Decoded:
                if (beyondUnload) {
                    // 尚未挂载：直接释放包回落 Unloaded（无需宿主卸载）。
                    entry->package = CellPackage{};
                    entry->hasPackage = false;
                    entry->state = CellState::Unloaded;
                    entry->unloadTimer = 0.0f;
                }
                break;
            case CellState::Mounting:
                if (beyondUnload) {
                    // 半挂载状态已产生实体：交宿主销毁，转入 Unloading。
                    entry->state = CellState::Unloading;
                    entry->unloadTimer = 0.0f;
                }
                break;
            case CellState::Mounted:
                if (beyondUnload) {
                    entry->unloadTimer += dt;
                    if (entry->unloadTimer >= m_Config.unloadDelaySec) {
                        entry->state = CellState::Unloading;
                        entry->unloadTimer = 0.0f;
                    }
                } else {
                    entry->unloadTimer = 0.0f;
                }
                break;
            case CellState::Unloading:
                // 等待宿主 NotifyUnmounted。
                break;
        }
    }

    // 3) 重建 MountQueue（Decoded 且目标内；按 (环距离, y, x) 排序）。
    for (const CellCoord& coord : m_Coords) {
        const Entry* entry = FindEntry(coord);
        if (entry == nullptr || entry->state != CellState::Decoded) {
            continue;
        }
        const int dist = CellRingDistance(m_AnchorCell, coord);
        if (dist <= m_Config.loadRadius || entry->pinned) {
            m_MountQueue.push_back(coord);
        }
    }
    std::sort(m_MountQueue.begin(), m_MountQueue.end(), [this](const CellCoord& a,
                                                               const CellCoord& b) {
        const int da = CellRingDistance(m_AnchorCell, a);
        const int db = CellRingDistance(m_AnchorCell, b);
        if (da != db) {
            return da < db;
        }
        return a < b;
    });

    // 4) 重建 UnmountQueue（所有 Unloading cell，m_Coords 已按 (y,x) 排序）。
    for (const CellCoord& coord : m_Coords) {
        const Entry* entry = FindEntry(coord);
        if (entry != nullptr && entry->state == CellState::Unloading) {
            m_UnmountQueue.push_back(coord);
        }
    }

    RefreshStats();
}

void StreamScheduler::PushIoResult(CellCoord coord, bool ok, CellPackage&& package,
                                   std::string error) {
    const Entry* entry = FindEntry(coord);
    if (entry == nullptr || entry->state != CellState::IoInFlight) {
        return; // 过期/重复结果：对应 cell 已不在等待 IO
    }
    PendingIo pending;
    pending.coord = coord;
    pending.ok = ok;
    if (ok) {
        pending.package = std::move(package);
    }
    pending.error = std::move(error);
    m_PendingIo.push_back(std::move(pending));
    RefreshStats();
}

CellState StreamScheduler::StateOf(const CellCoord& coord) const noexcept {
    const Entry* entry = FindEntry(coord);
    return entry == nullptr ? CellState::Unloaded : entry->state;
}

const CellPackage* StreamScheduler::PackageOf(const CellCoord& coord) const noexcept {
    const Entry* entry = FindEntry(coord);
    if (entry == nullptr || !entry->hasPackage) {
        return nullptr;
    }
    switch (entry->state) {
        case CellState::Decoded:
        case CellState::Mounting:
        case CellState::Mounted:
            return &entry->package;
        default:
            return nullptr;
    }
}

std::vector<CellStatus> StreamScheduler::SnapshotCells() const {
    std::vector<CellStatus> out;
    out.reserve(m_Coords.size());
    for (const CellCoord& coord : m_Coords) {
        const Entry* entry = FindEntry(coord);
        if (entry == nullptr) {
            continue;
        }
        CellStatus status;
        status.coord = coord;
        status.state = entry->state;
        status.pinned = entry->pinned;
        status.ringDistance = CellRingDistance(m_AnchorCell, coord);
        status.unloadTimer = entry->unloadTimer;
        status.retryCooldown = entry->retryCooldown;
        out.push_back(status);
    }
    return out;
}

bool StreamScheduler::BeginMount(CellCoord coord) {
    Entry* entry = FindEntry(coord);
    if (entry == nullptr || entry->state != CellState::Decoded || !entry->hasPackage) {
        return false;
    }
    entry->state = CellState::Mounting;
    entry->unloadTimer = 0.0f;
    // 已开始挂载的 cell 从本帧 MountQueue 移除，统计保持实时。
    m_MountQueue.erase(std::remove(m_MountQueue.begin(), m_MountQueue.end(), coord),
                       m_MountQueue.end());
    RefreshStats();
    return true;
}

bool StreamScheduler::NotifyMounted(CellCoord coord) {
    Entry* entry = FindEntry(coord);
    if (entry == nullptr || entry->state != CellState::Mounting) {
        return false;
    }
    entry->state = CellState::Mounted;
    entry->unloadTimer = 0.0f;
    ++m_Stats.totalMounted;
    RefreshStats();
    return true;
}

bool StreamScheduler::NotifyUnmounted(CellCoord coord) {
    Entry* entry = FindEntry(coord);
    if (entry == nullptr || entry->state != CellState::Unloading) {
        return false;
    }
    entry->state = CellState::Unloaded;
    entry->package = CellPackage{};
    entry->hasPackage = false;
    entry->unloadTimer = 0.0f;
    entry->retryCooldown = 0.0f;
    ++m_Stats.totalUnmounted;
    m_UnmountQueue.erase(std::remove(m_UnmountQueue.begin(), m_UnmountQueue.end(), coord),
                         m_UnmountQueue.end());
    RefreshStats();
    return true;
}

bool StreamScheduler::NotifyMountFailed(CellCoord coord) {
    Entry* entry = FindEntry(coord);
    if (entry == nullptr || entry->state != CellState::Mounting) {
        return false;
    }
    entry->state = CellState::Unloaded;
    entry->package = CellPackage{};
    entry->hasPackage = false;
    entry->unloadTimer = 0.0f;
    entry->retryCooldown = m_Config.retryDelaySec;
    ++m_Stats.totalMountFailed;
    RefreshStats();
    return true;
}

int StreamScheduler::RemainingEntityBudget() const noexcept {
    return std::max(0, m_Config.budget.entitiesPerFrame - m_Stats.entitiesMountedThisFrame);
}

int StreamScheduler::RemainingGpuBudget() const noexcept {
    return std::max(0, m_Config.budget.gpuResourcesPerFrame - m_Stats.gpuResourcesThisFrame);
}

bool StreamScheduler::TryConsumeMountBudget(int entities, int gpuResources) noexcept {
    if (entities < 0 || gpuResources < 0) {
        return false;
    }
    if (entities > RemainingEntityBudget() || gpuResources > RemainingGpuBudget()) {
        return false;
    }
    m_Stats.entitiesMountedThisFrame += entities;
    m_Stats.gpuResourcesThisFrame += gpuResources;
    m_Stats.peakEntitiesMountedPerFrame =
        std::max(m_Stats.peakEntitiesMountedPerFrame, m_Stats.entitiesMountedThisFrame);
    m_Stats.peakGpuResourcesPerFrame =
        std::max(m_Stats.peakGpuResourcesPerFrame, m_Stats.gpuResourcesThisFrame);
    return true;
}

void StreamScheduler::SetPinned(CellCoord coord, bool pinned) {
    Entry* entry = FindEntry(coord);
    if (entry == nullptr) {
        return;
    }
    entry->pinned = pinned;
    if (pinned) {
        entry->unloadTimer = 0.0f;
    }
    RefreshStats();
}

bool StreamScheduler::IsPinned(const CellCoord& coord) const noexcept {
    const Entry* entry = FindEntry(coord);
    return entry != nullptr && entry->pinned;
}

bool StreamScheduler::AdoptMounted(CellCoord coord, CellPackage package) {
    Entry* entry = FindEntry(coord);
    if (entry == nullptr) {
        return false;
    }
    entry->state = CellState::Mounted;
    entry->package = std::move(package);
    entry->hasPackage = true;
    entry->unloadTimer = 0.0f;
    entry->retryCooldown = 0.0f;
    m_MountQueue.erase(std::remove(m_MountQueue.begin(), m_MountQueue.end(), coord),
                       m_MountQueue.end());
    m_UnmountQueue.erase(std::remove(m_UnmountQueue.begin(), m_UnmountQueue.end(), coord),
                         m_UnmountQueue.end());
    RefreshStats();
    return true;
}

bool StreamScheduler::ForceUnloaded(CellCoord coord) {
    Entry* entry = FindEntry(coord);
    if (entry == nullptr) {
        return false;
    }
    entry->state = CellState::Unloaded;
    entry->package = CellPackage{};
    entry->hasPackage = false;
    entry->unloadTimer = 0.0f;
    entry->retryCooldown = 0.0f;
    m_MountQueue.erase(std::remove(m_MountQueue.begin(), m_MountQueue.end(), coord),
                       m_MountQueue.end());
    m_UnmountQueue.erase(std::remove(m_UnmountQueue.begin(), m_UnmountQueue.end(), coord),
                         m_UnmountQueue.end());
    RefreshStats();
    return true;
}

} // namespace gs
