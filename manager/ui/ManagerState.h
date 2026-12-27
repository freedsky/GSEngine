#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "manager/core/Launcher.h"
#include "manager/core/MigrationService.h"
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

// 升级迁移的后台任务（与 PublishJob 同构）：线程只持有 shared_ptr 到本结构（不碰 Layer 成员）。
struct MigrationJob {
    std::mutex mutex;
    std::vector<std::string> lines;
    std::atomic<bool> running{true};
    std::atomic<bool> ok{false};
    int succeeded = 0; // 持锁读
    int failed = 0;    // 持锁读
    std::string summary; // 完成后可读（持锁）
};

// 升级迁移弹窗状态（项目页单项目「升级 SDK...」与引擎版本页「批量升级」共用）。
struct MigrationDialog {
    bool batch = false;
    std::string sourceVersion;            // 单项目：当前版本；批量：被引用版本
    std::vector<std::string> projectDirs; // 候选项目（批量：全部引用者）
    std::vector<std::string> projectNames;
    std::vector<SdkVersionInfo> targets;  // 目标候选（打开弹窗时的 registry 快照）
    int targetIndex = 0;

    // 预览结果（打开时与切换目标版本时由 ManagerLayer::UpdateMigrationPreview 重算）
    int previewedTarget = -1;
    std::string blocker;                  // 非空：禁用「确认升级」并展示原因
    bool hasDiff = false;
    bool diffHasDanger = false;
    MigrationDiff diff;
    std::vector<std::string> projectLines; // 批量：逐项目「可升级 / 跳过（原因）」
    std::vector<std::string> eligibleDirs; // 实际将执行迁移的项目

    std::shared_ptr<MigrationJob> job;
    bool jobHandled = true;
};

enum class ManagerModal {
    None = 0,
    DeleteSdk,
    DeleteProject,
    EmbedProject,
    LaunchEditorFallback,
    MigrateProject,
    BatchMigrate,
    MigrationProgress,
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

    // 启动编辑器回退确认（全局兜底）：弹层展示的解析结果与即将执行的完整命令行
    ProjectInfo pendingEditorProject;
    EditorExeResolution pendingEditorResolution;
    std::string pendingEditorCommandLine;

    // 设置页「检测编辑器版本」诊断结果
    std::string editorVersionMessage;
    bool editorVersionMismatch = false;

    // 引擎版本页「引用该版本的项目」缓存（selectedSdkIndex 变化或 RefreshAll 后重算）
    int sdkRefForIndex = -1;
    std::vector<std::string> sdkRefProjects;

    // 升级迁移弹窗 / 后台任务
    MigrationDialog migration;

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
    std::function<void()> launchEditorFallbackConfirmed; // 回退弹层确认：用待启动解析结果启动
    std::function<void()> detectEditorVersion;           // 设置页：检测编辑器版本
    std::function<void(const ProjectInfo&)> requestMigrateProject; // 项目页：打开「升级 SDK...」弹窗
    std::function<void()> requestBatchMigrate;           // 引擎版本页：批量升级引用该版本的项目
    std::function<void()> migrationPreview;              // 迁移弹窗：目标版本变化后重算差异/阻断
    std::function<void()> startMigration;                // 迁移弹窗确认：后台执行
    std::function<void()> migrationJobDismissed;         // 迁移进度弹窗关闭：刷新与 toast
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
