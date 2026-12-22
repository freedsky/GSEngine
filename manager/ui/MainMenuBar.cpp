#include "manager/ui/MainMenuBar.h"

#include "imgui.h"

namespace gs::manager {

void MainMenuBar::Draw(UiState& ui, const ManagerActions& actions) {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    if (ImGui::BeginMenu("文件")) {
        if (ImGui::MenuItem("刷新", "F5")) {
            if (actions.refreshAll) {
                actions.refreshAll();
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("退出", "Alt+F4")) {
            if (actions.exitApp) {
                actions.exitApp();
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("视图")) {
        if (ImGui::MenuItem("项目", nullptr, ui.tab == ManagerTab::Projects)) {
            ui.tab = ManagerTab::Projects;
            ui.tabRequest = true;
        }
        if (ImGui::MenuItem("新建项目", nullptr, ui.tab == ManagerTab::NewProject)) {
            ui.tab = ManagerTab::NewProject;
            ui.tabRequest = true;
        }
        if (ImGui::MenuItem("引擎版本", nullptr, ui.tab == ManagerTab::Sdk)) {
            ui.tab = ManagerTab::Sdk;
            ui.tabRequest = true;
        }
        if (ImGui::MenuItem("设置", nullptr, ui.tab == ManagerTab::Settings)) {
            ui.tab = ManagerTab::Settings;
            ui.tabRequest = true;
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("帮助")) {
        if (ImGui::MenuItem("关于 GSEngine Manager")) {
            ui.modal = ManagerModal::About;
            ui.modalPopupOpened = false;
        }
        ImGui::EndMenu();
    }
    ImGui::EndMainMenuBar();
}

} // namespace gs::manager
