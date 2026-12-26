#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "manager/core/ProjectService.h"
#include "manager/core/SdkService.h"
#include "manager/core/SettingsStore.h"

namespace gs::manager {

enum class ManagerTab {
    Projects = 0,
    NewProject = 1,
    Sdk = 2,
    Settings = 3,
};

// 发布脚本的后台任务：线程只持有 shared_ptr 到本结构（不碰 Layer 成员）。
// running / ok 由工作线程写、渲染线程无锁读 → 用 atomic；lines 仍由 mutex 保护。
struct PublishJob {
    std::mutex mutex;
    std::vector<std::string> lines;
    std::atomic<bool> running{true};
    std::atomic<bool> ok{false};
    int exitCode = -1; // 仅在 running=false 后由持锁方读取
};

enum class ManagerModal {
    None = 0,
    DeleteSdk,
    DeleteProject,
    EmbedProject,
    About,
};

// 管理器界面状态与跨页数据（唯一实例由 ManagerLayer 持有）。
struct UiState {
    ManagerTab tab = ManagerTab::Projects;
    bool tabRequest = false; // true 时下一帧强制选中 ui.tab 对应页签
    ManagerModal modal = ManagerModal::None;
    bool modalPopupOpened = false;

    ManagerSettings settings;
    std::vector<RecentProject> recent;
    std::vector<ProjectInfo> projects;
    std::vector<SdkVersionInfo> sdkVersions;
    std::vector<TemplateInfo> templates;

    std::string exeDir;
    std::string settingsPath;
    std::string recentPath;
    std::string selectedProjectDir;
    int selectedSdkIndex = 0;
    int launchConfigIndex = 0; // 0=Debug 1=Release

    // 新建项目页
    char newName[256] = {};
    char newLocation[1024] = {};
    bool newEmbed = false;
    bool newGitInit = false;
    int newSdkIndex = 0;
    int newTemplateIndex = 0;
    std::string createLog;

    // 设置页编辑缓冲
    char editEngineDir[1024] = {};
    char editSdkRepo[1024] = {};
    char editProjectsDir[1024] = {};
    char editEditorExe[1024] = {};
    std::string editEditorApi = "opengl";

    // 引擎版本页
    bool publishAllowDirty = false;
    bool publishSkipBuild = false;
    bool publishHandled = true;
    std::shared_ptr<PublishJob> publishJob;
    std::string verifyMessage;
    std::string modalTarget;   // 删除版本：版本号；删除/embed 项目：项目目录
    std::string modalWarning;  // 删除版本：仍引用该版本的项目；删除项目：embed/无效等提示

    // 底部状态提示
    std::string toast;
    bool toastError = false;
    double toastExpire = 0.0;

    void SetToast(const std::string& message, bool error = false, double now = 0.0);
};

// 界面 → ManagerLayer 的动作回调（避免页签直接改核心状态/起进程）。
struct ManagerActions {
    std::function<void()> refreshAll;
    std::function<void()> applySettings;
    std::function<void()> resetSettings;
    std::function<void(const std::string&)> setEditorApi;
    std::function<void()> createProject;
    std::function<void()> startPublish;
    std::function<void()> requestDeleteSdk;
    std::function<void()> requestEmbed;
    std::function<void(const std::string&)> deleteSdkConfirmed;
    std::function<void()> embedConfirmed;
    std::function<void(const ProjectInfo&)> requestDeleteProject;
    std::function<void(const std::string&)> deleteProjectConfirmed;
    std::function<void(const ProjectInfo&, const std::string&)> launchGame;
    std::function<void(const ProjectInfo&)> launchEditor;
    std::function<void(const ProjectInfo&)> openFolder;
    std::function<void()> exitApp;
};

// 按目录查找项目（找不到返回 nullptr）。
inline const ProjectInfo* FindProject(const UiState& ui, const std::string& dir) {
    for (const ProjectInfo& info : ui.projects) {
        if (info.dir == dir) {
            return &info;
        }
    }
    return nullptr;
}

inline const ProjectInfo* SelectedProject(const UiState& ui) {
    return ui.selectedProjectDir.empty() ? nullptr : FindProject(ui, ui.selectedProjectDir);
}

// 当前选中的 SDK 版本（无则 nullptr）。
inline const SdkVersionInfo* SelectedSdk(const UiState& ui) {
    if (ui.selectedSdkIndex < 0 ||
        static_cast<std::size_t>(ui.selectedSdkIndex) >= ui.sdkVersions.size()) {
        return nullptr;
    }
    return &ui.sdkVersions[static_cast<std::size_t>(ui.selectedSdkIndex)];
}

} // namespace gs::manager
