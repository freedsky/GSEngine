#include "manager/ui/ProjectsTab.h"

#include <string>

#include "imgui.h"
#include "manager/core/Launcher.h"
#include "manager/ui/Widgets.h"

namespace gs::manager {

void DrawProjectsTab(UiState& ui, const ManagerActions& actions) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("项目列表");
    ImGui::SameLine();
    if (ImGui::Button("刷新")) {
        if (actions.refreshAll) {
            actions.refreshAll();
        }
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("启动配置");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    const char* configs[] = {"Debug", "Release"};
    int configIndex = ui.launchConfigIndex == 1 ? 1 : 0;
    if (ImGui::Combo("##launch_config", &configIndex, configs, 2)) {
        ui.launchConfigIndex = configIndex;
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("编辑器后端");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(175.0f);
    const char* apiLabels[kEditorApiOptionCount] = {};
    for (int i = 0; i < kEditorApiOptionCount; ++i) {
        apiLabels[i] = kEditorApiOptions[i].label;
    }
    int apiIndex = EditorApiIndexOf(ui.settings.editorApi);
    if (ImGui::Combo("##editor_api", &apiIndex, apiLabels, kEditorApiOptionCount)) {
        if (actions.setEditorApi) {
            actions.setEditorApi(kEditorApiOptions[apiIndex].value);
        }
    }
    if (ImGui::IsItemHovered()) {
        const EditorApiOption& option = kEditorApiOptions[EditorApiIndexOf(ui.settings.editorApi)];
        ImGui::SetTooltip("%s\n启动编辑器时传入 --api=%s（立即写入 manager.settings.json）",
                          option.hint, option.value);
    }
    ImGui::SameLine();
    widgets::HintText("双击行选中后可在「引擎版本」页锁定到项目（embed）");

    const float footerHeight = 112.0f;
    const float tableHeight = ImGui::GetContentRegionAvail().y - footerHeight;
    const bool hasProjects = !ui.projects.empty();

    if (!hasProjects) {
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        widgets::HintText("还没有项目。到「新建项目」页创建第一个项目，或检查「设置」页的默认项目位置。");
    } else if (ImGui::BeginTable("##projects_table", 5,
                                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                    ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                                ImVec2(0.0f, tableHeight > 120.0f ? tableHeight : 120.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("名称", ImGuiTableColumnFlags_WidthFixed, 150.0f);
        ImGui::TableSetupColumn("路径", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("SDK 版本", ImGuiTableColumnFlags_WidthFixed, 170.0f);
        ImGui::TableSetupColumn("状态", ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn("操作", ImGuiTableColumnFlags_WidthFixed, 470.0f);
        ImGui::TableHeadersRow();

        const char* configName = ui.launchConfigIndex == 1 ? "Release" : "Debug";
        for (std::size_t i = 0; i < ui.projects.size(); ++i) {
            const ProjectInfo& info = ui.projects[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            const bool selected = (info.dir == ui.selectedProjectDir);
            if (ImGui::Selectable(info.name.c_str(), selected,
                                  ImGuiSelectableFlags_SpanAllColumns |
                                      ImGuiSelectableFlags_AllowOverlap)) {
                ui.selectedProjectDir = info.dir;
            }

            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(info.dir.c_str());
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", info.dir.c_str());
            }

            ImGui::TableSetColumnIndex(2);
            if (!info.valid) {
                ImGui::TextDisabled("—");
            } else if (info.sdkOk) {
                if (info.embedded) {
                    ImGui::Text("embed (%s)", info.sdkVersion.c_str());
                } else {
                    ImGui::Text("%s", info.sdkVersion.c_str());
                }
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
                ImGui::TextUnformatted(info.sdkRef.empty() ? "未配置" : info.sdkRef.c_str());
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", info.sdkError.c_str());
                }
            }

            ImGui::TableSetColumnIndex(3);
            if (!info.valid) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
                ImGui::TextUnformatted("无效");
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", info.error.c_str());
                }
            } else if (info.sdkOk) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.85f, 0.52f, 1.0f));
                ImGui::TextUnformatted("就绪");
                ImGui::PopStyleColor();
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
                ImGui::TextUnformatted("SDK 缺失");
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", info.sdkError.c_str());
                }
            }

            ImGui::TableSetColumnIndex(4);
            ImGui::BeginDisabled(!info.valid);
            if (ImGui::Button("启动游戏")) {
                if (actions.launchGame) {
                    actions.launchGame(info, configName);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("启动编辑器")) {
                if (actions.launchEditor) {
                    actions.launchEditor(info);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("打开目录")) {
                if (actions.openFolder) {
                    actions.openFolder(info);
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("升级 SDK...")) {
                if (actions.requestMigrateProject) {
                    actions.requestMigrateProject(info);
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("把项目迁移到更新的 SDK 快照（仅低 → 高）：展示 SHA256 差异报告，"
                                  "迁移前备份，编译验证失败自动回滚");
            }
            ImGui::SameLine();
            if (ImGui::Button("删除...")) {
                if (actions.requestDeleteProject) {
                    actions.requestDeleteProject(info);
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("删除项目及本地全部文件（弹出二次确认；embed 的 engine-sdk 一并删除）");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::Separator();
    if (const ProjectInfo* selected = SelectedProject(ui)) {
        ImGui::Text("已选中: %s", selected->name.c_str());
        if (!selected->valid) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
            ImGui::TextWrapped("错误: %s", selected->error.c_str());
            ImGui::PopStyleColor();
        } else {
            ImGui::TextDisabled("目录: %s", selected->dir.c_str());
            ImGui::TextDisabled("SDK 引用: %s → %s（版本 %s%s）", selected->sdkRef.c_str(),
                                selected->sdkPath.c_str(), selected->sdkVersion.c_str(),
                                selected->embedded ? "，embed" : "");
            if (!selected->sdkOk) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
                ImGui::TextWrapped("SDK 解析失败: %s", selected->sdkError.c_str());
                ImGui::PopStyleColor();
            }
            // 编辑器版本绑定：展示「启动编辑器」实际会用的来源（快照 / 全局兜底）。
            const EditorExeResolution editorRes = Launcher::ResolveEditorExe(*selected, ui.settings);
            const std::string editorTag = Launcher::DescribeEditorSource(*selected, editorRes);
            if (editorRes.warning.empty()) {
                ImGui::TextDisabled("将用编辑器: %s %s", editorTag.c_str(), editorRes.exePath.c_str());
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
                ImGui::TextWrapped("将用编辑器: %s %s（%s）", editorTag.c_str(),
                                   editorRes.exePath.c_str(), editorRes.warning.c_str());
                ImGui::PopStyleColor();
            }
        }
    } else {
        widgets::HintText("尚未选中项目：点击上方列表中的行；选中后可在「引擎版本」页锁定到项目（embed）。");
    }
}

} // namespace gs::manager
