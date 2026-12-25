#include "manager/ui/Widgets.h"

#include <cstdio>
#include <string>

#include "imgui.h"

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
