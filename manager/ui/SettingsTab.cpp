#include "manager/ui/SettingsTab.h"

#include "imgui.h"
#include "manager/ui/Widgets.h"

namespace gs::manager {

void DrawSettingsTab(UiState& ui, const ManagerActions& actions) {
    ImGui::TextUnformatted("全局路径设置");
    widgets::HintText("绝对路径只集中保存在 exe 同目录的 manager.settings.json；生成的项目目录树内不写引擎源码路径。");
    ImGui::Separator();

    const float labelWidth = 140.0f;
    const float inputWidth = ImGui::GetContentRegionAvail().x - labelWidth - 24.0f;
    widgets::PathInput("引擎仓库目录", ui.editEngineDir, sizeof(ui.editEngineDir), inputWidth);
    widgets::HintText("模板 template/、工具 tools/、编辑器 exe 的基准（默认 D:/GSEngine）。");
    widgets::PathInput("SDK 仓库目录", ui.editSdkRepo, sizeof(ui.editSdkRepo), inputWidth);
    widgets::HintText("registry.json 与 <版本>/ 快照所在位置（默认 <引擎目录>/gs-sdk）。");
    widgets::PathInput("默认项目位置", ui.editProjectsDir, sizeof(ui.editProjectsDir), inputWidth);
    widgets::HintText("「新建项目」页的默认位置，也是「项目」页自动扫描的目录（默认 D:/games）。");
    widgets::PathInput("编辑器可执行文件（兜底）", ui.editEditorExe, sizeof(ui.editEditorExe), inputWidth);
    widgets::HintText("兜底 GSEngineEditor.exe（默认 <引擎目录>/x64/Debug/GSEngineEditor.exe）："
                      "仅当项目 SDK 快照不含编辑器时才使用；快照含编辑器时「启动编辑器」直接用快照内的 exe。");

    ImGui::TextUnformatted("编辑器图形后端");
    ImGui::SetNextItemWidth(260.0f);
    const char* apiLabels[kEditorApiOptionCount] = {};
    for (int i = 0; i < kEditorApiOptionCount; ++i) {
        apiLabels[i] = kEditorApiOptions[i].label;
    }
    int apiIndex = EditorApiIndexOf(ui.editEditorApi);
    if (ImGui::Combo("##edit_editor_api", &apiIndex, apiLabels, kEditorApiOptionCount)) {
        ui.editEditorApi = kEditorApiOptions[apiIndex].value;
    }
    widgets::HintText("启动编辑器时传入 --api=...：OpenGL（默认稳定）/ Vulkan / 自动（Vulkan 优先，失败回退 GL）；"
                      "「项目」页顶部也可直接切换并立即保存。");

    ImGui::Spacing();
    if (ImGui::Button("检测编辑器版本", ImVec2(160.0f, 0.0f))) {
        if (actions.detectEditorVersion) {
            actions.detectEditorVersion();
        }
    }
    ImGui::SameLine();
    widgets::HintText("运行选中项目实际将使用的编辑器（快照内 GSEngineEditor.exe，回退时才是兜底 editorExe）--version，"
                      "与该项目 SDK 版本比对（未选项目时按所选 SDK）；仅诊断提示。");
    if (!ui.editorVersionMessage.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui.editorVersionMismatch
                                                 ? ImVec4(1.0f, 0.68f, 0.28f, 1.0f)
                                                 : ImVec4(0.45f, 0.85f, 0.52f, 1.0f));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(ui.editorVersionMessage.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    ImGui::Spacing();
    if (ImGui::Button("保存设置", ImVec2(140.0f, 32.0f))) {
        if (actions.applySettings) {
            actions.applySettings();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("恢复默认", ImVec2(140.0f, 32.0f))) {
        if (actions.resetSettings) {
            actions.resetSettings();
        }
    }
    ImGui::SameLine();
    widgets::HintText("保存后立即重新扫描项目与 SDK 版本；恢复默认只填入输入框，需再点「保存设置」生效。");

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Text("设置文件: %s", ui.settingsPath.c_str());
    ImGui::Text("最近项目: %s", ui.recentPath.c_str());
    ImGui::Text("当前生效: engineDir=%s", ui.settings.engineDir.c_str());
    ImGui::Text("          sdkRepo=%s", ui.settings.sdkRepo.c_str());
    ImGui::Text("          projectsDir=%s", ui.settings.projectsDir.c_str());
    ImGui::Text("          editorExe=%s", ui.settings.editorExe.c_str());
    ImGui::Text("          editorApi=%s", ui.settings.editorApi.c_str());
}

} // namespace gs::manager
