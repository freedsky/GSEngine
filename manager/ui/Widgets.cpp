#include "manager/ui/Widgets.h"

#include <cstddef>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "imgui.h"
#include "manager/core/PathUtil.h"

namespace gs::manager::widgets {

void HintText(const char* text) {
    ImGui::TextDisabled("%s", text);
}

bool PathInput(const char* label, char* buffer, std::size_t size, float inputWidth) {
    ImGui::TextUnformatted(label);
    if (inputWidth > 0.0f) {
        ImGui::SetNextItemWidth(inputWidth);
    }
    // 可见标签已单独绘制；InputText 只用隐藏 ID（"##label"），避免右侧再画出重复标签。
    const std::string hiddenId = std::string("##input_") + label;
    return ImGui::InputText(hiddenId.c_str(), buffer, size);
}

std::string FormatBytes(std::uint64_t bytes) {
    char buffer[64] = {};
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        std::snprintf(buffer, sizeof(buffer), "%.2f GB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ull * 1024ull) {
        std::snprintf(buffer, sizeof(buffer), "%.1f MB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ull) {
        std::snprintf(buffer, sizeof(buffer), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llu B",
                      static_cast<unsigned long long>(bytes));
    }
    return buffer;
}

namespace {

void OpenIfNeeded(UiState& ui, const char* popupId) {
    if (!ui.modalPopupOpened) {
        ui.modalPopupOpened = true;
        ImGui::OpenPopup(popupId);
    }
}

void CloseModal(UiState& ui) {
    ui.modal = ManagerModal::None;
    ui.modalPopupOpened = false;
    ImGui::CloseCurrentPopup();
}

std::string ShortBuildDate(const std::string& buildDate) {
    std::string out = buildDate.size() > 16 ? buildDate.substr(0, 16) : buildDate;
    for (char& c : out) {
        if (c == 'T') {
            c = ' ';
        }
    }
    return out;
}

std::string TargetVersionLabel(const SdkVersionInfo& info) {
    std::string label = info.version + "  [" + ShortBuildDate(info.buildDate) + "]";
    if (info.dirty) {
        label += " dirty";
    }
    label += info.hasEditor ? " 含编辑器" : " 无编辑器";
    if (!info.snapshotValid) {
        label += " 不可用";
    }
    return label;
}

constexpr std::size_t kMaxDiffLinesPerSection = 60;

void DrawMigrationDiff(const MigrationDiff& diff) {
    ImGui::Text("差异报告 %s → %s：新增 %zu · 头文件变化 %zu · 高危(头文件删除) %zu · "
                "运行库/资源变化 %zu · 非头文件移除 %zu",
                diff.fromVersion.c_str(), diff.toVersion.c_str(), diff.added.size(),
                diff.changedHeaders.size(), diff.removedHeaders.size(), diff.changedRuntime.size(),
                diff.removedRuntime.size());
    ImGui::BeginChild("##migration_diff", ImVec2(0.0f, 170.0f), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (diff.TotalChanges() == 0) {
        HintText("两份快照清单除 sdk.json 外完全一致（无差异）。");
    }
    if (!diff.removedHeaders.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
        ImGui::Text("[高危] 头文件删除 %zu 条（破坏性变更，升级后可能编译失败）",
                    diff.removedHeaders.size());
        for (std::size_t i = 0; i < diff.removedHeaders.size() && i < kMaxDiffLinesPerSection; ++i) {
            ImGui::BulletText("%s", diff.removedHeaders[i].path.c_str());
        }
        if (diff.removedHeaders.size() > kMaxDiffLinesPerSection) {
            ImGui::TextDisabled("  … 其余 %zu 条略", diff.removedHeaders.size() - kMaxDiffLinesPerSection);
        }
        ImGui::PopStyleColor();
    }
    if (!diff.changedHeaders.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
        ImGui::Text("[警告] 头文件变化 %zu 条（既有 API 可能变动，需重编译验证）",
                    diff.changedHeaders.size());
        for (std::size_t i = 0; i < diff.changedHeaders.size() && i < kMaxDiffLinesPerSection; ++i) {
            ImGui::BulletText("%s", diff.changedHeaders[i].path.c_str());
        }
        if (diff.changedHeaders.size() > kMaxDiffLinesPerSection) {
            ImGui::TextDisabled("  … 其余 %zu 条略", diff.changedHeaders.size() - kMaxDiffLinesPerSection);
        }
        ImGui::PopStyleColor();
    }
    if (!diff.changedRuntime.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
        ImGui::Text("[警告] 库 / 编辑器 / 资源变化 %zu 条（行为差异）", diff.changedRuntime.size());
        for (std::size_t i = 0; i < diff.changedRuntime.size() && i < kMaxDiffLinesPerSection; ++i) {
            ImGui::BulletText("[%s] %s", MigrationService::CategoryLabel(diff.changedRuntime[i].category),
                              diff.changedRuntime[i].path.c_str());
        }
        if (diff.changedRuntime.size() > kMaxDiffLinesPerSection) {
            ImGui::TextDisabled("  … 其余 %zu 条略", diff.changedRuntime.size() - kMaxDiffLinesPerSection);
        }
        ImGui::PopStyleColor();
    }
    if (!diff.removedRuntime.empty()) {
        ImGui::TextDisabled("[提示] 非头文件移除 %zu 条", diff.removedRuntime.size());
        for (std::size_t i = 0; i < diff.removedRuntime.size() && i < kMaxDiffLinesPerSection; ++i) {
            ImGui::BulletText("[%s] %s", MigrationService::CategoryLabel(diff.removedRuntime[i].category),
                              diff.removedRuntime[i].path.c_str());
        }
    }
    if (!diff.added.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.82f, 0.95f, 1.0f));
        ImGui::Text("[新增] 新增能力 %zu 条", diff.added.size());
        for (std::size_t i = 0; i < diff.added.size() && i < kMaxDiffLinesPerSection; ++i) {
            ImGui::BulletText("%s", diff.added[i].path.c_str());
        }
        if (diff.added.size() > kMaxDiffLinesPerSection) {
            ImGui::TextDisabled("  … 其余 %zu 条略", diff.added.size() - kMaxDiffLinesPerSection);
        }
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
}

} // namespace

void DrawModals(UiState& ui, const ManagerActions& actions) {
    constexpr ImGuiWindowFlags kModalFlags = ImGuiWindowFlags_AlwaysAutoResize |
                                             ImGuiWindowFlags_NoSavedSettings;

    if (ui.modal == ManagerModal::DeleteSdk) {
        OpenIfNeeded(ui, "删除 SDK 版本###modal_delete_sdk");
        if (ImGui::BeginPopupModal("删除 SDK 版本###modal_delete_sdk", nullptr, kModalFlags)) {
            ImGui::Text("即将删除 SDK 版本 %s（含快照目录，操作不可撤销）",
                        ui.modalTarget.c_str());
            if (!ui.modalWarning.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.25f, 1.0f));
                ImGui::TextUnformatted(ui.modalWarning.c_str());
                ImGui::PopStyleColor();
            }
            ImGui::Spacing();
            ImGui::TextDisabled("删除后引用该版本的项目会显示「SDK 缺失」，需要改选版本或重新发布。");
            ImGui::Spacing();
            if (ImGui::Button("确认删除", ImVec2(120.0f, 0.0f))) {
                const std::string target = ui.modalTarget;
                CloseModal(ui);
                if (actions.deleteSdkConfirmed) {
                    actions.deleteSdkConfirmed(target);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
            }
            ImGui::EndPopup();
        }
        return;
    }

    if (ui.modal == ManagerModal::DeleteProject) {
        OpenIfNeeded(ui, "删除项目###modal_delete_project");
        if (ImGui::BeginPopupModal("删除项目###modal_delete_project", nullptr, kModalFlags)) {
            ImGui::TextUnformatted("即将删除整个项目目录（含本地全部文件，操作不可撤销）：");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.25f, 1.0f));
            ImGui::TextWrapped("%s", ui.modalTarget.c_str());
            ImGui::PopStyleColor();
            if (!ui.modalWarning.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.25f, 1.0f));
                ImGui::TextWrapped("%s", ui.modalWarning.c_str());
                ImGui::PopStyleColor();
            }
            ImGui::Spacing();
            ImGui::TextDisabled("assets、build、.editor 等目录将全部删除；若正在被编辑器占用，删除会失败。");
            ImGui::Spacing();
            if (ImGui::Button("确认删除", ImVec2(120.0f, 0.0f))) {
                const std::string target = ui.modalTarget;
                CloseModal(ui);
                if (actions.deleteProjectConfirmed) {
                    actions.deleteProjectConfirmed(target);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
            }
            ImGui::EndPopup();
        }
        return;
    }

    if (ui.modal == ManagerModal::EmbedProject) {
        OpenIfNeeded(ui, "锁定到项目###modal_embed");
        if (ImGui::BeginPopupModal("锁定到项目###modal_embed", nullptr, kModalFlags)) {
            ImGui::Text("把项目使用的 SDK 快照复制进项目并锁定（embed）：");
            ImGui::Spacing();
            ImGui::Text("项目: %s", ui.modalTarget.c_str());
            ImGui::TextDisabled("  将快照完整复制到 <项目>/engine-sdk（约 861 MB，文件只读）");
            ImGui::TextDisabled("  project.json 的 sdk → local://engine-sdk");
            ImGui::TextDisabled(
                "  vcxproj 的 GSSDK_DIR 一行 → $(ProjectDir)engine-sdk\\（其余文件零改动）");
            ImGui::Spacing();
            if (ImGui::Button("确认锁定", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
                if (actions.embedConfirmed) {
                    actions.embedConfirmed();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
            }
            ImGui::EndPopup();
        }
        return;
    }

    if (ui.modal == ManagerModal::LaunchEditorFallback) {
        OpenIfNeeded(ui, "启动编辑器（全局兜底）###modal_launch_editor_fallback");
        if (ImGui::BeginPopupModal("启动编辑器（全局兜底）###modal_launch_editor_fallback", nullptr,
                                   kModalFlags)) {
            const ProjectInfo& project = ui.pendingEditorProject;
            const EditorExeResolution& resolved = ui.pendingEditorResolution;
            ImGui::Text("项目: %s", project.name.c_str());
            ImGui::TextDisabled("  %s", project.dir.c_str());
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.25f, 1.0f));
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
            ImGui::TextUnformatted(resolved.warning.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::TextUnformatted("将执行的命令行:");
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.80f, 0.86f, 0.90f, 1.0f));
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
            ImGui::TextUnformatted(ui.pendingEditorCommandLine.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            const bool exeMissing = resolved.exePath.empty() || !IsRegularFile(resolved.exePath);
            if (exeMissing) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
                ImGui::TextUnformatted(
                    resolved.exePath.empty()
                        ? "全局兜底编辑器未配置：请先到「设置」页填写 editorExe，或为项目发布含编辑器的新快照。"
                        : "全局兜底编辑器不存在：请先到「设置」页修正 editorExe，或为项目发布含编辑器的新快照。");
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            }
            ImGui::Spacing();
            ImGui::TextDisabled("来源: %s", resolved.source == EditorExeSource::FallbackGlobal
                                                  ? "全局兜底（快照不含编辑器）"
                                                  : "其他");
            ImGui::Spacing();
            ImGui::BeginDisabled(exeMissing);
            if (ImGui::Button("仍要启动", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
                if (actions.launchEditorFallbackConfirmed) {
                    actions.launchEditorFallbackConfirmed();
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
            }
            ImGui::EndPopup();
        }
        return;
    }

    if (ui.modal == ManagerModal::MigrateProject || ui.modal == ManagerModal::BatchMigrate) {
        const bool batch = ui.modal == ManagerModal::BatchMigrate;
        const char* popupId =
            batch ? "批量升级 SDK###modal_batch_migrate" : "升级项目 SDK###modal_migrate_project";
        OpenIfNeeded(ui, popupId);
        if (ImGui::BeginPopupModal(popupId, nullptr, kModalFlags)) {
            MigrationDialog& dlg = ui.migration;
            if (!batch) {
                ImGui::Text("项目: %s",
                            dlg.projectNames.empty() ? "?" : dlg.projectNames[0].c_str());
                ImGui::TextDisabled("  %s",
                                    dlg.projectDirs.empty() ? "" : dlg.projectDirs[0].c_str());
                ImGui::Text("当前 SDK: %s",
                            dlg.sourceVersion.empty() ? "（不可用）" : dlg.sourceVersion.c_str());
            } else {
                ImGui::Text("源版本: %s（被 %zu 个项目引用）", dlg.sourceVersion.c_str(),
                            dlg.projectDirs.size());
                ImGui::BeginChild("##migration_projects", ImVec2(0.0f, 70.0f),
                                  ImGuiChildFlags_Borders);
                for (std::size_t i = 0; i < dlg.projectDirs.size(); ++i) {
                    const char* name = i < dlg.projectNames.size() ? dlg.projectNames[i].c_str() : "?";
                    ImGui::Text("- %s  (%s)", name, dlg.projectDirs[i].c_str());
                }
                ImGui::EndChild();
            }
            ImGui::Spacing();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("目标版本");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(400.0f);
            const bool hasTarget = dlg.targetIndex >= 0 &&
                                   static_cast<std::size_t>(dlg.targetIndex) < dlg.targets.size();
            const std::string preview =
                hasTarget ? TargetVersionLabel(dlg.targets[static_cast<std::size_t>(dlg.targetIndex)])
                          : std::string("（无可用版本）");
            if (ImGui::BeginCombo("##migration_target", preview.c_str())) {
                for (int i = 0; i < static_cast<int>(dlg.targets.size()); ++i) {
                    const SdkVersionInfo& info = dlg.targets[static_cast<std::size_t>(i)];
                    const bool selected = (i == dlg.targetIndex);
                    const std::string label = TargetVersionLabel(info);
                    if (ImGui::Selectable(label.c_str(), selected)) {
                        dlg.targetIndex = i;
                        if (actions.migrationPreview) {
                            actions.migrationPreview();
                        }
                    }
                    if (selected) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
            if (batch && !dlg.projectLines.empty()) {
                ImGui::Spacing();
                ImGui::BeginChild("##migration_status", ImVec2(0.0f, 58.0f), ImGuiChildFlags_Borders);
                for (const std::string& line : dlg.projectLines) {
                    ImGui::TextWrapped("%s", line.c_str());
                }
                ImGui::EndChild();
            }
            ImGui::Spacing();
            if (!dlg.blocker.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 38.0f);
                ImGui::TextUnformatted(dlg.blocker.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            } else if (dlg.hasDiff) {
                DrawMigrationDiff(dlg.diff);
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.25f, 1.0f));
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 38.0f);
                ImGui::TextUnformatted(
                    "升级后场景一旦被新编辑器保存即无法回退（仅支持低 → 高）；迁移前自动备份"
                    "（git 项目开 migrate/<target> 分支，否则备份到 .editor/migration-backup），"
                    "编译验证失败自动回滚。");
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            }
            ImGui::Spacing();
            const bool canConfirm = dlg.blocker.empty() && dlg.hasDiff && !dlg.eligibleDirs.empty();
            ImGui::BeginDisabled(!canConfirm);
            const std::string confirmLabel =
                batch ? ("确认升级 " + std::to_string(dlg.eligibleDirs.size()) + " 个项目")
                      : std::string("确认升级");
            if (ImGui::Button(confirmLabel.c_str(), ImVec2(190.0f, 0.0f))) {
                CloseModal(ui);
                if (actions.startMigration) {
                    actions.startMigration();
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
            }
            ImGui::EndPopup();
        }
        return;
    }

    if (ui.modal == ManagerModal::MigrationProgress) {
        OpenIfNeeded(ui, "SDK 迁移###modal_migration_progress");
        if (ImGui::BeginPopupModal("SDK 迁移###modal_migration_progress", nullptr, kModalFlags)) {
            const std::shared_ptr<MigrationJob>& job = ui.migration.job;
            std::vector<std::string> lines;
            bool running = false;
            bool ok = false;
            std::string summary;
            if (job != nullptr) {
                std::lock_guard<std::mutex> lock(job->mutex);
                lines = job->lines;
                running = job->running;
                ok = job->ok;
                summary = job->summary;
            }
            if (running) {
                ImGui::TextUnformatted("正在迁移 SDK（复制快照 / 编译验证可能需要数十秒，请勿关闭管理器）...");
            } else if (ok) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.85f, 0.52f, 1.0f));
                ImGui::TextUnformatted(("迁移完成：" + summary).c_str());
                ImGui::PopStyleColor();
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
                ImGui::TextUnformatted(("迁移结束：" + summary).c_str());
                ImGui::PopStyleColor();
            }
            ImGui::BeginChild("##migration_log", ImVec2(820.0f, 270.0f), ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_AlwaysVerticalScrollbar);
            for (const std::string& line : lines) {
                ImGui::TextUnformatted(line.c_str());
            }
            if (running) {
                ImGui::SetScrollHereY(1.0f);
            }
            ImGui::EndChild();
            ImGui::Spacing();
            ImGui::BeginDisabled(running);
            if (ImGui::Button("关闭", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
                if (actions.migrationJobDismissed) {
                    actions.migrationJobDismissed();
                }
            }
            ImGui::EndDisabled();
            if (running) {
                ImGui::SameLine();
                ImGui::TextDisabled("运行中…");
            }
            ImGui::EndPopup();
        }
        return;
    }

    if (ui.modal == ManagerModal::About) {
        OpenIfNeeded(ui, "关于 GSEngine Manager###modal_about");
        if (ImGui::BeginPopupModal("关于 GSEngine Manager###modal_about", nullptr, kModalFlags)) {
            ImGui::TextUnformatted("GSEngine Manager —— 游戏工程隔离流水线的可视化入口");
            ImGui::Spacing();
            ImGui::TextDisabled("引擎 → SDK 不可变快照（gs-sdk/<commit7>）→ 游戏工程（project.json 引用）");
            ImGui::TextDisabled("四页签：项目 / 新建项目 / 引擎版本 / 设置");
            ImGui::TextDisabled("状态文件：manager.settings.json、recent_projects.json、manager.imgui.ini");
            ImGui::Spacing();
            if (ImGui::Button("关闭", ImVec2(120.0f, 0.0f))) {
                CloseModal(ui);
            }
            ImGui::EndPopup();
        }
    }
}

} // namespace gs::manager::widgets
