#include "manager/ui/NewProjectTab.h"

#include <string>

#include "imgui.h"
#include "manager/core/PathUtil.h"
#include "manager/ui/Widgets.h"

namespace gs::manager {

void DrawNewProjectTab(UiState& ui, const ManagerActions& actions) {
    ImGui::TextUnformatted("新建游戏项目");
    widgets::HintText("从所选模板生成独立项目目录（模板替换、资源基线复制由 create_project.ps1 完成）。");
    ImGui::Separator();

    const float labelColumn = 120.0f;
    ImGui::BeginChild("##new_project_form", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar);

    const float inputWidth = ImGui::GetContentRegionAvail().x - labelColumn - 16.0f;
    widgets::PathInput("项目名称", ui.newName, sizeof(ui.newName), inputWidth);
    widgets::PathInput("项目位置", ui.newLocation, sizeof(ui.newLocation), inputWidth);
    widgets::HintText("默认取「设置」页的默认项目位置，可任意修改（支持中文与空格路径）。");

    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("模板");
    ImGui::SameLine(labelColumn + 4.0f);
    auto selectedTemplate = [&ui]() -> const TemplateInfo* {
        if (ui.newTemplateIndex < 0 ||
            static_cast<std::size_t>(ui.newTemplateIndex) >= ui.templates.size()) {
            return nullptr;
        }
        return &ui.templates[static_cast<std::size_t>(ui.newTemplateIndex)];
    };
    std::string templatePreview = "（无可用模板）";
    if (const TemplateInfo* current = selectedTemplate()) {
        templatePreview = current->name + "（" + current->id + " v" +
                          std::to_string(current->version) + "）";
    }
    ImGui::SetNextItemWidth(inputWidth);
    ImGui::BeginDisabled(ui.templates.empty());
    if (ImGui::BeginCombo("##new_project_template", templatePreview.c_str())) {
        for (std::size_t i = 0; i < ui.templates.size(); ++i) {
            const TemplateInfo& info = ui.templates[i];
            const bool selected = (static_cast<int>(i) == ui.newTemplateIndex);
            const std::string label = info.name + "（" + info.id + " v" +
                                      std::to_string(info.version) + "）";
            if (ImGui::Selectable(label.c_str(), selected)) {
                ui.newTemplateIndex = static_cast<int>(i);
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
            if (ImGui::IsItemHovered() && !info.description.empty()) {
                ImGui::SetTooltip("%s", info.description.c_str());
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (ui.templates.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
        ImGui::TextUnformatted("  未发现可用模板：请检查引擎目录下 template/<模板>/template.json。");
        ImGui::PopStyleColor();
    } else if (const TemplateInfo* current = selectedTemplate();
               current != nullptr && !current->description.empty()) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + labelColumn);
        ImGui::PushTextWrapPos(0.0f);
        widgets::HintText(current->description.c_str());
        ImGui::PopTextWrapPos();
    }

    // SDK 版本下拉：默认最新（registry 列表第一个）。
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("SDK 版本");
    ImGui::SameLine(labelColumn + 4.0f);
    ImGui::SetNextItemWidth(inputWidth);
    const char* sdkPreview = "（无可用版本）";
    std::string sdkPreviewBuffer;
    if (ui.newSdkIndex >= 0 &&
        static_cast<std::size_t>(ui.newSdkIndex) < ui.sdkVersions.size()) {
        const SdkVersionInfo& info = ui.sdkVersions[static_cast<std::size_t>(ui.newSdkIndex)];
        sdkPreviewBuffer = info.version + (info.dirty ? "（dirty）" : "") + " · " + info.toolset;
        sdkPreview = sdkPreviewBuffer.c_str();
    }
    const bool hasSdk = !ui.sdkVersions.empty();
    ImGui::BeginDisabled(!hasSdk);
    if (ImGui::BeginCombo("##new_project_sdk", sdkPreview)) {
        for (std::size_t i = 0; i < ui.sdkVersions.size(); ++i) {
            const SdkVersionInfo& info = ui.sdkVersions[i];
            const bool selected = (static_cast<int>(i) == ui.newSdkIndex);
            const std::string label = info.version + (info.dirty ? "（dirty）" : "") + " · " +
                                      info.toolset + (info.dirExists ? "" : " · 目录缺失");
            if (ImGui::Selectable(label.c_str(), selected)) {
                ui.newSdkIndex = static_cast<int>(i);
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (!hasSdk) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.68f, 0.28f, 1.0f));
        ImGui::TextUnformatted("  尚未发布任何 SDK 版本：请先到「引擎版本」页点「从引擎发布」。");
        ImGui::PopStyleColor();
    }

    ImGui::Spacing();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + labelColumn);
    ImGui::Checkbox("创建为 embed 项目（复制快照进项目，约 861 MB，锁定版本）##new_embed",
                    &ui.newEmbed);
    widgets::HintText("默认不勾选：共享引用 gs-sdk://<版本>（磁盘成本≈0）；勾选后 project.json 为 local://engine-sdk。");
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + labelColumn);
    ImGui::Checkbox("初始化 git 仓库（git init）##new_git", &ui.newGitInit);

    ImGui::Spacing();
    std::string nameError;
    const bool nameValid = ProjectService::ValidateName(ui.newName, nameError);
    const std::string location = NormalizePath(ui.newLocation);
    const bool locationValid = !location.empty();
    const std::string targetDir =
        (nameValid && locationValid) ? JoinPath(AbsolutePath(location), ui.newName) : std::string{};
    const bool targetExists = !targetDir.empty() && PathExists(targetDir);
    const bool sdkValid = hasSdk && ui.newSdkIndex >= 0 &&
                          static_cast<std::size_t>(ui.newSdkIndex) < ui.sdkVersions.size();
    const bool templateValid = ui.newTemplateIndex >= 0 &&
                               static_cast<std::size_t>(ui.newTemplateIndex) < ui.templates.size();
    const bool canCreate = nameValid && locationValid && !targetExists && sdkValid && templateValid;
    if (!nameValid && ui.newName[0] != '\0') {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
        ImGui::TextWrapped("%s", nameError.c_str());
        ImGui::PopStyleColor();
    }
    if (!locationValid && ui.newLocation[0] != '\0') {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
        ImGui::TextUnformatted("项目位置不能为空。");
        ImGui::PopStyleColor();
    }
    if (targetExists) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.42f, 1.0f));
        ImGui::Text("目标目录已存在: %s", targetDir.c_str());
        ImGui::PopStyleColor();
    }
    if (!targetDir.empty() && !targetExists) {
        widgets::HintText(("将创建到: " + targetDir).c_str());
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(!canCreate);
    if (ImGui::Button("创建项目", ImVec2(160.0f, 34.0f))) {
        if (actions.createProject) {
            actions.createProject();
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    widgets::HintText("创建成功后自动回到「项目」页并选中新项目。");

    ImGui::Spacing();
    ImGui::TextUnformatted("创建输出");
    ImGui::BeginChild("##create_log", ImVec2(0.0f, 160.0f), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (ui.createLog.empty()) {
        widgets::HintText("（尚未创建）");
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.80f, 0.86f, 0.90f, 1.0f));
        ImGui::TextUnformatted(ui.createLog.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

} // namespace gs::manager
