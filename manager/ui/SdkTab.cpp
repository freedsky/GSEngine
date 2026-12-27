#include "manager/ui/SdkTab.h"

#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "imgui.h"
#include "core/Log.h"
#include "manager/core/PathUtil.h"
#include "manager/core/SdkService.h"
#include "manager/ui/Widgets.h"

namespace gs::manager {
namespace {

std::string ShortCommit(const std::string& commit) {
    return commit.size() > 10 ? commit.substr(0, 10) : commit;
}

} // namespace

void DrawSdkTab(UiState& ui, const ManagerActions& actions) {
    ImGui::TextUnformatted("引擎版本（SDK 快照）");
    ImGui::SameLine();
    widgets::HintText(ui.settings.sdkRepo.c_str());
    ImGui::SameLine();
    if (ImGui::Button("刷新")) {
        if (actions.refreshAll) {
            actions.refreshAll();
        }
    }
    ImGui::Separator();

    // ---- 版本列表 ----
    if (ui.sdkVersions.empty()) {
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
        widgets::HintText("registry.json 中还没有已发布版本；点击下方「从引擎发布」生成第一个快照。");
    } else if (ImGui::BeginTable("##sdk_table", 8,
                                 ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                     ImGuiTableFlags_ScrollY |
                                     ImGuiTableFlags_SizingStretchProp,
                                 ImVec2(0.0f, 142.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("版本", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("引擎提交", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("构建时间", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("工具集", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("占用", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("dirty", ImGuiTableColumnFlags_WidthFixed, 64.0f);
        ImGui::TableSetupColumn("编辑器", ImGuiTableColumnFlags_WidthFixed, 64.0f);
        ImGui::TableSetupColumn("状态", ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableHeadersRow();
        for (std::size_t i = 0; i < ui.sdkVersions.size(); ++i) {
            const SdkVersionInfo& info = ui.sdkVersions[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            const bool selected = (static_cast<int>(i) == ui.selectedSdkIndex);
            if (ImGui::Selectable(info.version.c_str(), selected,
                                  ImGuiSelectableFlags_SpanAllColumns |
                                      ImGuiSelectableFlags_AllowOverlap)) {
                ui.selectedSdkIndex = static_cast<int>(i);
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(ShortCommit(info.engineCommit).c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(info.buildDate.c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(info.toolset.c_str());
            ImGui::TableSetColumnIndex(4);
            ImGui::TextUnformatted(widgets::FormatBytes(info.sizeBytes).c_str());
            ImGui::TableSetColumnIndex(5);
            if (info.dirty) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
                ImGui::TextUnformatted("dirty");
                ImGui::PopStyleColor();
            } else {
                ImGui::TextDisabled("否");
            }
            ImGui::TableSetColumnIndex(6);
            if (info.hasEditor) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.85f, 0.52f, 1.0f));
                ImGui::TextUnformatted("含");
                ImGui::PopStyleColor();
            } else {
                ImGui::TextDisabled("—");
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(info.hasEditor
                                      ? "快照 bin/x64/<Cfg>/ 内含 GSEngineEditor.exe：项目启动编辑器时直接使用该 exe"
                                      : "快照不含编辑器（历史快照或 -SkipEditor 发布）：启动编辑器将走全局兜底并二次确认");
            }
            ImGui::TableSetColumnIndex(7);
            if (info.snapshotValid) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.85f, 0.52f, 1.0f));
                ImGui::TextUnformatted("可用");
                ImGui::PopStyleColor();
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
                ImGui::TextUnformatted(info.dirExists ? "缺 sdk.json" : "目录缺失");
                ImGui::PopStyleColor();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // ---- 发布 / 校验 / 删除 ----
    const SdkVersionInfo* selectedSdk = SelectedSdk(ui);
    const bool publishing = ui.publishJob != nullptr && ui.publishJob->running;

    ImGui::Spacing();
    ImGui::BeginDisabled(publishing);
    if (ImGui::Button(publishing ? "发布中..." : "从引擎发布", ImVec2(150.0f, 30.0f))) {
        if (actions.startPublish) {
            actions.startPublish();
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(publishing);
    ImGui::Checkbox("允许脏工作区 (-AllowDirty)", &ui.publishAllowDirty);
    ImGui::SameLine();
    ImGui::Checkbox("跳过构建 (-SkipBuild，复用已有库)", &ui.publishSkipBuild);
    ImGui::EndDisabled();
    ImGui::SameLine();
    widgets::HintText("调 tools/export_sdk.ps1；快照不可变（同版本重复发布会被拒绝）");

    ImGui::BeginDisabled(selectedSdk == nullptr || publishing);
    if (ImGui::Button("校验快照 (SHA256)")) {
        const std::string sdkDir = JoinPath(ui.settings.sdkRepo, selectedSdk->version);
        std::vector<std::string> samples;
        const SdkVerifyResult result = SdkService::VerifySnapshot(sdkDir, &samples);
        char summary[256] = {};
        std::snprintf(summary, sizeof(summary), "校验 %s：共 %d 文件，匹配 %d，缺失 %d，哈希不符 %d",
                      selectedSdk->version.c_str(), result.total, result.matched, result.missing,
                      result.mismatched);
        ui.verifyMessage = summary;
        if (result.ok()) {
            ui.verifyMessage += " — 通过";
            GS_LOG_INFO("管理器: {}", ui.verifyMessage);
            ui.SetToast(ui.verifyMessage, false);
        } else {
            ui.verifyMessage += " — 未通过";
            for (const std::string& sample : samples) {
                ui.verifyMessage += "\n  " + sample;
            }
            GS_LOG_WARN("管理器: {}", ui.verifyMessage);
            ui.SetToast("快照校验未通过，详见版本页提示", true);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("删除选中版本...")) {
        if (actions.requestDeleteSdk) {
            actions.requestDeleteSdk();
        }
    }
    ImGui::EndDisabled();
    if (!ui.verifyMessage.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.80f, 0.86f, 0.90f, 1.0f));
        ImGui::TextWrapped("%s", ui.verifyMessage.c_str());
        ImGui::PopStyleColor();
    }

    // ---- 引用该版本的项目 / 批量升级（P5）----
    ImGui::Separator();
    if (selectedSdk == nullptr) {
        widgets::HintText("未选中版本：在列表中点击某个版本可查看引用它的项目并批量升级。");
    } else {
        if (ui.sdkRefForIndex != ui.selectedSdkIndex) {
            ui.sdkRefForIndex = ui.selectedSdkIndex;
            ui.sdkRefProjects =
                ProjectService::FindReferencing(ui.settings, ui.recent, selectedSdk->version);
        }
        ImGui::AlignTextToFramePadding();
        ImGui::Text("引用 %s 的项目: %zu 个", selectedSdk->version.c_str(), ui.sdkRefProjects.size());
        if (!ui.sdkRefProjects.empty()) {
            ImGui::SameLine();
            ImGui::BeginDisabled(publishing);
            if (ImGui::Button("批量升级...")) {
                if (actions.requestBatchMigrate) {
                    actions.requestBatchMigrate();
                }
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("把引用该版本的项目逐个升级到更新快照（各项目独立备份与回滚，仅低 → 高）");
            }
            ImGui::SameLine();
            std::string names;
            for (std::size_t i = 0; i < ui.sdkRefProjects.size() && i < 6; ++i) {
                if (i != 0) {
                    names += "、";
                }
                const ProjectInfo* p = FindProject(ui, ui.sdkRefProjects[i]);
                names += p != nullptr ? p->name : ui.sdkRefProjects[i];
            }
            if (ui.sdkRefProjects.size() > 6) {
                names += "…";
            }
            widgets::HintText(names.c_str());
        }
    }

    // ---- 锁定到项目（embed）----
    ImGui::Separator();
    const ProjectInfo* project = SelectedProject(ui);
    if (project == nullptr) {
        widgets::HintText("未选中项目：先到「项目」页点击选中一个项目，再回到这里执行「锁定到项目（embed）」。");
    } else if (!project->valid) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
        ImGui::Text("选中项目无效：%s", project->error.c_str());
        ImGui::PopStyleColor();
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::Text("当前选中项目: %s（%s）", project->name.c_str(), project->dir.c_str());
        ImGui::SameLine();
        const bool alreadyEmbedded = project->embedded;
        ImGui::BeginDisabled(alreadyEmbedded || publishing);
        if (ImGui::Button(alreadyEmbedded ? "已锁定 embed" : "锁定到项目（embed）...")) {
            if (actions.requestEmbed) {
                actions.requestEmbed();
            }
        }
        ImGui::EndDisabled();
        if (alreadyEmbedded) {
            ImGui::SameLine();
            widgets::HintText("该项目已使用 local://engine-sdk，无需重复锁定");
        } else if (!project->sdkOk) {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
            ImGui::TextUnformatted("SDK 当前不可用，无法锁定");
            ImGui::PopStyleColor();
        }
    }

    // ---- 发布日志（流式）----
    ImGui::Separator();
    std::string logTitle = "发布输出（实时）";
    if (publishing) {
        logTitle += " — 运行中...";
    } else if (ui.publishJob != nullptr) {
        logTitle += ui.publishJob->ok ? " — 完成（exit=0）" : " — 失败";
    }
    ImGui::TextUnformatted(logTitle.c_str());
    ImGui::BeginChild("##publish_log", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar);
    std::vector<std::string> lines;
    bool running = false;
    bool hasJob = ui.publishJob != nullptr;
    if (hasJob) {
        std::lock_guard<std::mutex> lock(ui.publishJob->mutex);
        lines = ui.publishJob->lines;
        running = ui.publishJob->running;
    }
    if (!hasJob || lines.empty()) {
        widgets::HintText(hasJob ? "（等待输出...）"
                                 : "点击「从引擎发布」调用 tools/export_sdk.ps1，构建/打包/自检输出会逐行显示在这里。");
    } else {
        for (const std::string& line : lines) {
            ImGui::TextUnformatted(line.c_str());
        }
        if (running) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();
}

} // namespace gs::manager
