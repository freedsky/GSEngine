#include "editor/ui/WorldPanel.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "imgui.h"

#include "core/Log.h"
#include "editor/core/EditorContext.h"
#include "editor/ui/EditorLayout.h"
#include "framework/World/WorldHost.h"

namespace gs::editor {
namespace {

// 四态色（计划书 M16.5 5.2）：灰=未加载、黄=加载/挂载中、绿=已挂载、橙=卸载中。
constexpr ImU32 kColorUnloaded = IM_COL32(96, 96, 102, 255);
constexpr ImU32 kColorLoading = IM_COL32(232, 196, 70, 255);
constexpr ImU32 kColorMounted = IM_COL32(76, 180, 96, 255);
constexpr ImU32 kColorUnloading = IM_COL32(240, 146, 46, 255);
// 清单网格缺格（非矩形清单时）画更暗的底。
constexpr ImU32 kColorMissing = IM_COL32(52, 52, 56, 255);
// 叠加标记：白框=常驻(pin)、蓝框=锚点、红点=脏、浅白框=悬停。
constexpr ImU32 kColorPin = IM_COL32(245, 245, 245, 255);
constexpr ImU32 kColorAnchor = IM_COL32(90, 170, 255, 255);
constexpr ImU32 kColorDirty = IM_COL32(255, 96, 48, 255);
constexpr ImU32 kColorHover = IM_COL32(255, 255, 255, 150);

ImU32 StateColor(gs::CellState state) {
    switch (state) {
        case gs::CellState::Unloaded: return kColorUnloaded;
        case gs::CellState::IoInFlight:
        case gs::CellState::Decoded:
        case gs::CellState::Mounting: return kColorLoading;
        case gs::CellState::Mounted: return kColorMounted;
        case gs::CellState::Unloading: return kColorUnloading;
    }
    return kColorMissing;
}

const char* StateZh(gs::CellState state) {
    switch (state) {
        case gs::CellState::Unloaded: return "未加载";
        case gs::CellState::IoInFlight: return "读包中";
        case gs::CellState::Decoded: return "已解码";
        case gs::CellState::Mounting: return "挂载中";
        case gs::CellState::Mounted: return "已挂载";
        case gs::CellState::Unloading: return "卸载中";
    }
    return "未知";
}

void StatRow(const char* label, const std::string& value) {
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine(150.0f);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextWrapped("%s", value.c_str());
    ImGui::PopTextWrapPos();
}

void LegendItem(ImU32 color, const char* text) {
    ImGui::ColorButton("##legend", ImGui::ColorConvertU32ToFloat4(color),
                       ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker |
                           ImGuiColorEditFlags_NoDragDrop,
                       ImVec2(14.0f, 14.0f));
    ImGui::SameLine(0.0f, 5.0f);
    ImGui::TextUnformatted(text);
}

void DrawLegend() {
    LegendItem(kColorUnloaded, "未加载");
    ImGui::SameLine(0.0f, 18.0f);
    LegendItem(kColorLoading, "加载中");
    ImGui::SameLine(0.0f, 18.0f);
    LegendItem(kColorMounted, "已挂载");
    ImGui::SameLine(0.0f, 18.0f);
    LegendItem(kColorUnloading, "卸载中");
    ImGui::TextDisabled("白框=常驻(pin)  蓝框=锚点 cell  红点=脏（待保存）  悬停看详情");
}

// cell 网格：x 从左到右递增、y 从上到下递增（与清单 (y,x) 顺序一致）。
void DrawGrid(const gs::WorldHost& host, const gs::StreamStats& stats,
              const std::vector<gs::CellStatus>& cells) {
    if (cells.empty()) {
        ImGui::TextDisabled("（世界清单没有 cell）");
        return;
    }
    int minX = cells.front().coord.x;
    int maxX = minX;
    int minY = cells.front().coord.y;
    int maxY = minY;
    std::map<std::pair<int, int>, const gs::CellStatus*> byCoord;
    for (const gs::CellStatus& cell : cells) {
        minX = std::min(minX, cell.coord.x);
        maxX = std::max(maxX, cell.coord.x);
        minY = std::min(minY, cell.coord.y);
        maxY = std::max(maxY, cell.coord.y);
        byCoord[{cell.coord.x, cell.coord.y}] = &cell;
    }
    const std::vector<gs::CellCoord> dirtyVec = host.DirtyCells();
    std::set<std::pair<int, int>> dirty;
    for (const gs::CellCoord& coord : dirtyVec) {
        dirty.insert({coord.x, coord.y});
    }

    const int cols = maxX - minX + 1;
    const int rows = maxY - minY + 1;
    const float spacing = 2.0f;
    const float avail = std::max(160.0f, ImGui::GetContentRegionAvail().x);
    const float cellPx = std::clamp(std::floor((avail - spacing * (cols + 1)) / cols), 10.0f, 34.0f);
    const float gridW = cols * cellPx + (cols - 1) * spacing;
    const float gridH = rows * cellPx + (rows - 1) * spacing;

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##world_cell_grid", ImVec2(gridW, gridH));
    const bool hovered = ImGui::IsItemHovered();
    int hoverX = 0;
    int hoverY = 0;
    bool hasHover = false;
    if (hovered) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const int col = static_cast<int>(std::floor((mouse.x - origin.x) / (cellPx + spacing)));
        const int row = static_cast<int>(std::floor((mouse.y - origin.y) / (cellPx + spacing)));
        if (col >= 0 && col < cols && row >= 0 && row < rows) {
            hoverX = minX + col;
            hoverY = minY + row;
            hasHover = true;
        }
    }

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            const int x = minX + col;
            const int y = minY + row;
            const ImVec2 p0(origin.x + col * (cellPx + spacing),
                            origin.y + row * (cellPx + spacing));
            const ImVec2 p1(p0.x + cellPx, p0.y + cellPx);
            const auto it = byCoord.find({x, y});
            ImU32 fill = kColorMissing;
            const gs::CellStatus* info = nullptr;
            if (it != byCoord.end()) {
                info = it->second;
                fill = StateColor(info->state);
            }
            drawList->AddRectFilled(p0, p1, fill);
            if (info == nullptr) {
                continue;
            }
            if (dirty.contains({x, y})) {
                drawList->AddRectFilled(ImVec2(p1.x - 6.0f, p0.y + 2.0f),
                                        ImVec2(p1.x - 2.0f, p0.y + 6.0f), kColorDirty);
            }
            if (info->pinned) {
                drawList->AddRect(ImVec2(p0.x + 0.75f, p0.y + 0.75f),
                                  ImVec2(p1.x - 0.75f, p1.y - 0.75f), kColorPin, 0.0f, 0, 1.5f);
            }
            if (x == stats.anchorCell.x && y == stats.anchorCell.y) {
                drawList->AddRect(ImVec2(p0.x + 1.0f, p0.y + 1.0f), ImVec2(p1.x - 1.0f, p1.y - 1.0f),
                                  kColorAnchor, 0.0f, 0, 2.0f);
            }
            if (hasHover && hoverX == x && hoverY == y) {
                drawList->AddRect(p0, p1, kColorHover, 0.0f, 0, 1.5f);
            }
        }
    }

    ImGui::TextDisabled("x {}..{}（左→右）  y {}..{}（上→下）  锚点 cell ({}, {})", minX, maxX, minY,
                        maxY, stats.anchorCell.x, stats.anchorCell.y);

    if (hasHover) {
        const auto it = byCoord.find({hoverX, hoverY});
        ImGui::BeginTooltip();
        ImGui::Text("cell (%d, %d)", hoverX, hoverY);
        if (it != byCoord.end()) {
            const gs::CellStatus& info = *it->second;
            ImGui::Text("状态 %s（%s）", StateZh(info.state), gs::CellStateName(info.state));
            ImGui::Text("环距离 %d%s", info.ringDistance, info.pinned ? "  常驻" : "");
            if (info.state == gs::CellState::Unloading) {
                ImGui::Text("卸载计时 %.2fs", info.unloadTimer);
            }
            if (info.state == gs::CellState::Unloaded && info.retryCooldown > 0.0f) {
                ImGui::Text("重试冷却 %.2fs", info.retryCooldown);
            }
            if (dirty.contains({hoverX, hoverY})) {
                ImGui::TextUnformatted("脏：保存时回写此 cell");
            }
        } else {
            ImGui::TextDisabled("世界清单无此 cell");
        }
        ImGui::EndTooltip();
    }
}

void DrawStats(gs::WorldHost& host, const gs::StreamStats& stats,
               const std::vector<gs::CellStatus>& cells) {
    int pinnedCount = 0;
    for (const gs::CellStatus& cell : cells) {
        if (cell.pinned) {
            ++pinnedCount;
        }
    }
    ImGui::SeparatorText("流送统计");
    StatRow("世界 / 帧", std::format("{} | 帧 {} | 锚点 cell ({}, {})", host.Index().name, stats.frame,
                                     stats.anchorCell.x, stats.anchorCell.y));
    StatRow("各态计数",
            std::format("未加载 {} | 读包 {} | 已解码 {} | 挂载中 {} | 已挂载 {} | 卸载中 {}（共 {}）",
                        stats.stateCounts[0], stats.stateCounts[1], stats.stateCounts[2],
                        stats.stateCounts[3], stats.stateCounts[4], stats.stateCounts[5],
                        stats.cellCount));
    StatRow("队列深度", std::format("提交 {} | 待挂载 {} | 待卸载 {} | 待收包 {}", stats.submitQueue,
                                    stats.mountQueue, stats.unmountQueue, stats.pendingIoResults));
    StatRow("本帧 / 峰值",
            std::format("收包 {}（峰 {}）| 实体 {}（峰 {}）| GPU {}（峰 {}）",
                        stats.packagesHarvestedThisFrame, stats.peakPackagesHarvestedPerFrame,
                        stats.entitiesMountedThisFrame, stats.peakEntitiesMountedPerFrame,
                        stats.gpuResourcesThisFrame, stats.peakGpuResourcesPerFrame));
    StatRow("累计",
            std::format("提交 {} | 解码 {} | 挂载 {} | 卸载 {} | IO失败 {} | 挂载失败 {}",
                        stats.totalSubmitted, stats.totalDecoded, stats.totalMounted,
                        stats.totalUnmounted, stats.totalIoFailed, stats.totalMountFailed));
    StatRow("运行态", std::format("运行 cell {}（根含挂载中）| 实体 {} | 常驻 {} cell | 脏 {} cell",
                                  host.MountedCells().size(), host.MountedEntityCount(), pinnedCount,
                                  host.DirtyCells().size()));
}

void DrawConfig(EditorContext& ctx, gs::WorldHost& host, bool& logPending) {
    constexpr int kPresetCount = 3;
    const char* kPresetNames[kPresetCount] = {"保守", "默认", "激进"};
    gs::StreamConfig presets[kPresetCount];
    presets[0].loadRadius = 2;
    presets[0].unloadRadius = 3;
    presets[0].unloadDelaySec = 2.0f;
    presets[0].budget.entitiesPerFrame = 128;
    presets[0].budget.gpuResourcesPerFrame = 32;
    presets[0].budget.packagesPerFrame = 4;
    presets[1] = gs::StreamConfig{}; // 默认 环3/4 延迟1.5s 实体256/GPU64/包8
    presets[2].loadRadius = 5;
    presets[2].unloadRadius = 6;
    presets[2].unloadDelaySec = 1.0f;
    presets[2].budget.entitiesPerFrame = 512;
    presets[2].budget.gpuResourcesPerFrame = 128;
    presets[2].budget.packagesPerFrame = 16;

    ImGui::SeparatorText("流送参数（关闭编辑器后写入 editor.settings.json，重启恢复）");
    for (int i = 0; i < kPresetCount; ++i) {
        if (i != 0) {
            ImGui::SameLine();
        }
        if (ImGui::SmallButton(kPresetNames[i])) {
            host.SetConfig(presets[i]);
            ctx.worldStreamConfig = host.Config();
            const gs::StreamConfig& c = ctx.worldStreamConfig;
            GS_LOG_INFO("世界: 流送预设应用 {} → 环 {}/{} 延迟 {:.2f}s 预算 实体 {}/GPU {}/包 {}",
                        kPresetNames[i], c.loadRadius, c.unloadRadius, c.unloadDelaySec,
                        c.budget.entitiesPerFrame, c.budget.gpuResourcesPerFrame,
                        c.budget.packagesPerFrame);
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("（保守 2/3 · 默认 3/4 · 激进 5/6）");

    gs::StreamConfig cfg = ctx.worldStreamConfig;
    bool changed = false;
    changed |= ImGui::SliderInt("加载环半径（cell）", &cfg.loadRadius, 0, 8);
    changed |= ImGui::SliderInt("卸载环半径（cell）", &cfg.unloadRadius, 0, 12);
    changed |= ImGui::SliderFloat("卸载延迟（秒）", &cfg.unloadDelaySec, 0.0f, 5.0f, "%.2f");
    changed |= ImGui::SliderInt("每帧实体预算", &cfg.budget.entitiesPerFrame, 1, 1024);
    changed |= ImGui::SliderInt("每帧 GPU 预算", &cfg.budget.gpuResourcesPerFrame, 1, 256);
    changed |= ImGui::SliderInt("每帧收包预算", &cfg.budget.packagesPerFrame, 1, 64);
    if (changed) {
        // 立即生效：WorldHost::SetConfig 钳制并写入调度器，回写钳制后的实际值
        // （例如卸载环被抬起 ≥ 加载环，滑条随之跟上）。
        host.SetConfig(cfg);
        ctx.worldStreamConfig = host.Config();
        logPending = true; // 松开滑条后再记一条日志，拖动过程不刷屏
    }
    if (logPending && !ImGui::IsAnyItemActive()) {
        logPending = false;
        const gs::StreamConfig& c = ctx.worldStreamConfig;
        GS_LOG_INFO("世界: 流送参数更新 环 {}/{} 延迟 {:.2f}s 预算 实体 {}/GPU {}/包 {}", c.loadRadius,
                    c.unloadRadius, c.unloadDelaySec, c.budget.entitiesPerFrame,
                    c.budget.gpuResourcesPerFrame, c.budget.packagesPerFrame);
    }
    ImGui::TextDisabled("当前生效: 环 %d/%d 延迟 %.2fs 预算 实体 %d/GPU %d/包 %d%s",
                        host.Config().loadRadius, host.Config().unloadRadius,
                        host.Config().unloadDelaySec, host.Config().budget.entitiesPerFrame,
                        host.Config().budget.gpuResourcesPerFrame,
                        host.Config().budget.packagesPerFrame,
                        host.IsFrozen() ? " | 播放中已冻结" : "");
}

} // namespace

void WorldPanel::Draw(EditorContext& ctx) {
    if (!ctx.showWorld) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float width = 480.0f;
    const float height = std::clamp(viewport->WorkSize.y * 0.85f, 460.0f, 900.0f);
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - width - 24.0f,
               viewport->WorkPos.y + 48.0f),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(kWorldWindow, &ctx.showWorld)) {
        ImGui::End();
        return;
    }

    if (ctx.worldHost == nullptr) {
        ImGui::TextDisabled("未进入世界模式");
        ImGui::Spacing();
        ImGui::TextWrapped("用「文件 → 打开世界…」或控制台 world.open <世界名|路径> 进入世界编辑模式；"
                           "打开后这里显示 cell 状态网格与流送参数。");
        ImGui::End();
        return;
    }

    gs::WorldHost& host = *ctx.worldHost;
    const gs::StreamStats& stats = host.Stats();
    const std::vector<gs::CellStatus> cells = host.Scheduler().SnapshotCells();

    ImGui::Text("世界: %s  |  %s", host.Index().name.c_str(), ctx.worldPath.c_str());
    if (host.IsFrozen()) {
        ImGui::TextColored(ImVec4(1.0f, 0.68f, 0.25f, 1.0f), "播放中：流送已冻结（不提交/不挂载/不卸载）");
    }

    ImGui::SeparatorText("cell 网格");
    DrawLegend();
    DrawGrid(host, stats, cells);
    DrawStats(host, stats, cells);
    DrawConfig(ctx, host, m_ConfigLogPending);

    ImGui::End();
}

} // namespace gs::editor
