#include "manager/ManagerLayer.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "imgui.h"

#include "app/EngineContext.h"
#include "core/Color.h"
#include "core/Log.h"
#include "manager/core/Launcher.h"
#include "manager/core/PathUtil.h"
#include "manager/core/ProjectService.h"
#include "manager/core/SdkService.h"
#include "manager/ui/MainMenuBar.h"
#include "manager/ui/NewProjectTab.h"
#include "manager/ui/ProjectsTab.h"
#include "manager/ui/SdkTab.h"
#include "manager/ui/SettingsTab.h"
#include "manager/ui/Widgets.h"
#include "platform/Window.h"
#include "render/Device.h"

namespace gs::manager {

void UiState::SetToast(const std::string& message, bool error, double now) {
    toast = message;
    toastError = error;
    toastExpire = now + 6.0;
}

namespace {

constexpr ImVec4 kErrorColor(0.95f, 0.42f, 0.42f, 1.0f);
constexpr ImVec4 kWarnColor(1.0f, 0.68f, 0.28f, 1.0f);
constexpr ImVec4 kOkColor(0.45f, 0.85f, 0.52f, 1.0f);

void CopyToBuffer(char* buffer, std::size_t size, const std::string& text) {
    if (size == 0) {
        return;
    }
    const std::size_t length = text.size() < size - 1 ? text.size() : size - 1;
    std::memcpy(buffer, text.data(), length);
    buffer[length] = '\0';
}

} // namespace

ManagerLayer::ManagerLayer() = default;

ManagerLayer::~ManagerLayer() = default;

void ManagerLayer::BindActions() {
    m_Actions.refreshAll = [this]() {
        RefreshAll();
        m_Ui.SetToast("已刷新：项目 " + std::to_string(m_Ui.projects.size()) + " 个，SDK 版本 " +
                          std::to_string(m_Ui.sdkVersions.size()) + " 个",
                      false, ImGui::GetTime());
    };

    m_Actions.applySettings = [this]() {
        ManagerSettings candidate;
        candidate.engineDir = m_Ui.editEngineDir;
        candidate.sdkRepo = m_Ui.editSdkRepo;
        candidate.projectsDir = m_Ui.editProjectsDir;
        candidate.editorExe = m_Ui.editEditorExe;
        candidate.editorApi = m_Ui.editEditorApi;
        candidate.Normalize();
        if (!candidate.Save(m_Ui.settingsPath)) {
            m_Ui.SetToast("设置写入失败: " + m_Ui.settingsPath, true, ImGui::GetTime());
            return;
        }
        const std::string oldProjectsDir = m_Ui.settings.projectsDir;
        m_Ui.settings = candidate;
        m_Ui.editorVersionMessage.clear();
        m_Ui.editorVersionMismatch = false;
        SyncEditBuffers();
        // 「新建项目」页的位置默认跟随默认项目位置（用户手工改过则保留其输入）。
        if (m_Ui.newLocation[0] == '\0' ||
            NormalizePath(m_Ui.newLocation) == oldProjectsDir) {
            CopyToBuffer(m_Ui.newLocation, sizeof(m_Ui.newLocation), candidate.projectsDir);
        }
        RefreshAll();
        GS_LOG_INFO(
            "管理器: 设置已保存（engineDir={} sdkRepo={} projectsDir={} editorExe={} editorApi={}）",
            m_Ui.settings.engineDir, m_Ui.settings.sdkRepo, m_Ui.settings.projectsDir,
            m_Ui.settings.editorExe, m_Ui.settings.editorApi);
        m_Ui.SetToast("设置已保存并重新扫描", false, ImGui::GetTime());
    };

    m_Actions.resetSettings = [this]() {
        const ManagerSettings defaults = ManagerSettings::Defaults();
        CopyToBuffer(m_Ui.editEngineDir, sizeof(m_Ui.editEngineDir), defaults.engineDir);
        CopyToBuffer(m_Ui.editSdkRepo, sizeof(m_Ui.editSdkRepo), defaults.sdkRepo);
        CopyToBuffer(m_Ui.editProjectsDir, sizeof(m_Ui.editProjectsDir), defaults.projectsDir);
        CopyToBuffer(m_Ui.editEditorExe, sizeof(m_Ui.editEditorExe), defaults.editorExe);
        m_Ui.editEditorApi = defaults.editorApi;
        m_Ui.SetToast("已填入默认值，点击「保存设置」生效", false, ImGui::GetTime());
    };

    // 项目页顶部快速切换编辑器后端：立即写 manager.settings.json（与设置页保存共用同一字段）。
    m_Actions.setEditorApi = [this](const std::string& api) {
        const std::string normalized = NormalizeEditorApi(api);
        if (m_Ui.settings.editorApi == normalized) {
            return;
        }
        m_Ui.settings.editorApi = normalized;
        m_Ui.editEditorApi = normalized;
        if (!m_Ui.settingsPath.empty() && !m_Ui.settings.Save(m_Ui.settingsPath)) {
            m_Ui.SetToast("设置写入失败: " + m_Ui.settingsPath, true, ImGui::GetTime());
            return;
        }
        GS_LOG_INFO("管理器: 编辑器图形后端已切换为 {}（--api={}）", normalized, normalized);
        m_Ui.SetToast(std::string("编辑器图形后端: ") + EditorApiLabel(normalized) +
                          "（启动编辑器时传入 --api=" + normalized + "）",
                      false, ImGui::GetTime());
    };

    m_Actions.createProject = [this]() {
        const std::string name = m_Ui.newName;
        const std::string location = m_Ui.newLocation;
        const SdkVersionInfo* sdk = nullptr;
        if (m_Ui.newSdkIndex >= 0 &&
            static_cast<std::size_t>(m_Ui.newSdkIndex) < m_Ui.sdkVersions.size()) {
            sdk = &m_Ui.sdkVersions[static_cast<std::size_t>(m_Ui.newSdkIndex)];
        }
        const std::string sdkVersion = sdk != nullptr ? sdk->version : std::string{};
        std::string templateId = "game-template";
        if (m_Ui.newTemplateIndex >= 0 &&
            static_cast<std::size_t>(m_Ui.newTemplateIndex) < m_Ui.templates.size()) {
            templateId = m_Ui.templates[static_cast<std::size_t>(m_Ui.newTemplateIndex)].id;
        }
        m_Ui.createLog.clear();
        GS_LOG_INFO("管理器: 请求创建项目 name={} location={} sdk={} template={} embed={} gitInit={}",
                    name, location, sdkVersion, templateId, m_Ui.newEmbed, m_Ui.newGitInit);
        std::string createdDir;
        const bool ok = ProjectService::Create(
            m_Ui.settings, name, location, sdkVersion, m_Ui.newEmbed, m_Ui.newGitInit, templateId,
            [this](const std::string& line) {
                m_Ui.createLog += line;
                m_Ui.createLog.push_back('\n');
            },
            &createdDir);
        if (!ok) {
            m_Ui.SetToast("创建失败，详见「创建输出」", true, ImGui::GetTime());
            return;
        }
        const ProjectInfo info = ProjectService::Load(createdDir, m_Ui.settings);
        AddOrTouchRecent(info.dir, info.name);
        RefreshAll();
        m_Ui.selectedProjectDir = info.dir;
        m_Ui.tab = ManagerTab::Projects;
        m_Ui.tabRequest = true;
        m_Ui.newName[0] = '\0';
        m_Ui.SetToast("已创建项目: " + info.name + "（" + info.dir + "）", false, ImGui::GetTime());
    };

    m_Actions.startPublish = [this]() {
        if (m_Ui.publishJob != nullptr && m_Ui.publishJob->running) {
            return;
        }
        const std::string script = JoinPath(m_Ui.settings.engineDir, "tools/export_sdk.ps1");
        if (!IsRegularFile(script)) {
            m_Ui.SetToast("找不到发布脚本: " + script, true, ImGui::GetTime());
            return;
        }
        if (m_PublishThread.joinable()) {
            m_PublishThread.join();
        }
        auto job = std::make_shared<PublishJob>();
        job->lines.push_back("[manager] 调用 " + script + " → sdkRepo=" + m_Ui.settings.sdkRepo);
        m_Ui.publishJob = job;
        m_Ui.publishHandled = false;
        m_Ui.verifyMessage.clear();
        const ManagerSettings settingsCopy = m_Ui.settings;
        const bool allowDirty = m_Ui.publishAllowDirty;
        const bool skipBuild = m_Ui.publishSkipBuild;
        GS_LOG_INFO("管理器: 开始发布 SDK（sdkRepo={} allowDirty={} skipBuild={}）",
                    settingsCopy.sdkRepo, allowDirty, skipBuild);
        m_PublishThread = std::thread([job, settingsCopy, allowDirty, skipBuild]() {
            int exitCode = -1;
            const bool ok = SdkService::Publish(
                settingsCopy, allowDirty, skipBuild,
                [job](const std::string& line) {
                    {
                        std::lock_guard<std::mutex> lock(job->mutex);
                        job->lines.push_back(line);
                    }
                    GS_LOG_INFO("publish| {}", line);
                },
                &exitCode);
            std::lock_guard<std::mutex> lock(job->mutex);
            job->ok = ok;
            job->exitCode = exitCode;
            job->running = false;
        });
    };

    m_Actions.requestDeleteSdk = [this]() {
        const SdkVersionInfo* sdk = SelectedSdk(m_Ui);
        if (sdk == nullptr) {
            return;
        }
        m_Ui.modalTarget = sdk->version;
        const std::vector<std::string> refs =
            ProjectService::FindReferencing(m_Ui.settings, m_Ui.recent, sdk->version);
        if (refs.empty()) {
            m_Ui.modalWarning.clear();
        } else {
            std::string warning = "警告：仍有 " + std::to_string(refs.size()) +
                                  " 个项目引用该版本，删除后它们将显示「SDK 缺失」：";
            for (const std::string& dir : refs) {
                warning += "\n  · " + dir;
            }
            m_Ui.modalWarning = warning;
        }
        m_Ui.modal = ManagerModal::DeleteSdk;
        m_Ui.modalPopupOpened = false;
    };

    m_Actions.deleteSdkConfirmed = [this](const std::string& version) {
        std::string error;
        if (!SdkService::DeleteVersion(m_Ui.settings.sdkRepo, version, error)) {
            GS_LOG_WARN("管理器: 删除 SDK 版本 {} 失败: {}", version, error);
            m_Ui.SetToast("删除失败: " + error, true, ImGui::GetTime());
            return;
        }
        RefreshAll();
        m_Ui.SetToast("已删除 SDK 版本: " + version, false, ImGui::GetTime());
    };

    m_Actions.requestDeleteProject = [this](const ProjectInfo& project) {
        m_Ui.modalTarget = project.dir;
        std::string warning;
        const bool dirExists = IsDirectory(project.dir);
        const bool hasManifest = dirExists && IsRegularFile(JoinPath(project.dir, "project.json"));
        if (!dirExists) {
            warning = "本地目录不存在：确认后仅移除最近项目记录，不会删除任何文件。";
        } else if (!hasManifest) {
            warning = "目录内缺少 project.json：不会删除任何文件，确认后仅移除这条最近项目记录。";
        } else {
            if (IsDirectory(JoinPath(project.dir, "engine-sdk"))) {
                warning = "该项目为 embed：目录内包含 engine-sdk 快照（只读，约 861 MB），将一并删除。";
            }
            if (!project.valid) {
                if (!warning.empty()) {
                    warning += "\n";
                }
                warning += "项目清单当前无效（" + project.error + "）；仍将删除整个项目目录。";
            }
        }
        m_Ui.modalWarning = warning;
        m_Ui.modal = ManagerModal::DeleteProject;
        m_Ui.modalPopupOpened = false;
        GS_LOG_INFO("管理器: 请求删除项目: {}", project.dir);
    };

    m_Actions.deleteProjectConfirmed = [this](const std::string& dir) {
        const std::string target = NormalizePath(dir);
        bool removedDir = false;
        if (IsDirectory(target)) {
            if (!IsRegularFile(JoinPath(target, "project.json"))) {
                // 目录还在但已不是项目：只移除记录，不删任意目录文件。
                RemoveRecent(target);
                if (NormalizePath(m_Ui.selectedProjectDir) == target) {
                    m_Ui.selectedProjectDir.clear();
                }
                RefreshAll();
                GS_LOG_WARN("管理器: 删除项目跳过（目录缺少 project.json，未删文件）: {}", target);
                m_Ui.SetToast("目录缺少 project.json，仅移除最近记录（未删除本地文件）: " + target, true,
                              ImGui::GetTime());
                return;
            }
            std::string error;
            if (!ProjectService::Delete(m_Ui.settings, target, error)) {
                GS_LOG_WARN("管理器: 删除项目失败 {}: {}", target, error);
                m_Ui.SetToast("删除失败: " + error, true, ImGui::GetTime());
                return;
            }
            removedDir = true;
        }
        RemoveRecent(target);
        if (NormalizePath(m_Ui.selectedProjectDir) == target) {
            m_Ui.selectedProjectDir.clear();
        }
        RefreshAll();
        GS_LOG_INFO("管理器: 已删除项目: {}（删除目录={}）", target, removedDir ? "是" : "否（记录失效）");
        m_Ui.SetToast(removedDir ? ("已删除项目及本地目录: " + target)
                                 : ("本地目录不存在，已移除失效记录: " + target),
                      false, ImGui::GetTime());
    };

    m_Actions.requestEmbed = [this]() {
        const ProjectInfo* project = SelectedProject(m_Ui);
        if (project == nullptr || !project->valid) {
            m_Ui.SetToast("请先在「项目」页选中一个有效项目", true, ImGui::GetTime());
            return;
        }
        m_Ui.modalTarget = project->dir;
        m_Ui.modal = ManagerModal::EmbedProject;
        m_Ui.modalPopupOpened = false;
    };

    m_Actions.embedConfirmed = [this]() {
        const std::string target = m_Ui.modalTarget;
        std::string output;
        GS_LOG_INFO("管理器: 请求锁定到项目（embed）: {}", target);
        if (!SdkService::EmbedProject(target, m_Ui.settings, output)) {
            GS_LOG_WARN("管理器: embed 失败: {}", output);
            m_Ui.SetToast("锁定失败: " + output, true, ImGui::GetTime());
            return;
        }
        GS_LOG_INFO("管理器: embed 完成: {}", output);
        const ProjectInfo info = ProjectService::Load(target, m_Ui.settings);
        AddOrTouchRecent(info.dir, info.name);
        RefreshAll();
        m_Ui.selectedProjectDir = info.dir;
        m_Ui.SetToast("已锁定到项目（embed）: " + info.name, false, ImGui::GetTime());
    };

    m_Actions.launchGame = [this](const ProjectInfo& project, const std::string& config) {
        const LaunchResult result = Launcher::LaunchGame(project, config);
        if (result.ok) {
            AddOrTouchRecent(project.dir, project.name);
            RefreshAll();
        }
        m_Ui.SetToast(result.message, !result.ok, ImGui::GetTime());
    };

    m_Actions.launchEditor = [this](const ProjectInfo& project) {
        // 编辑器版本绑定（方案书 §3）：先解析编辑器来源（纯函数），主路径直接启动；
        // 回退全局兜底时先弹二次确认（展示 warning 与将执行的完整命令行），确认后再启动。
        const EditorExeResolution resolved = Launcher::ResolveEditorExe(project, m_Ui.settings);
        if (!resolved.warning.empty()) {
            m_Ui.pendingEditorProject = project;
            m_Ui.pendingEditorResolution = resolved;
            m_Ui.pendingEditorCommandLine = Launcher::BuildEditorCommandLine(
                resolved.exePath, project.dir, project.startupScene, m_Ui.settings.editorApi);
            m_Ui.modal = ManagerModal::LaunchEditorFallback;
            m_Ui.modalPopupOpened = false;
            GS_LOG_WARN("管理器: 启动编辑器回退全局兜底（{}）: {}", project.dir, resolved.warning);
            return;
        }
        const LaunchResult result = Launcher::LaunchEditorResolved(project, m_Ui.settings, resolved);
        if (result.ok) {
            AddOrTouchRecent(project.dir, project.name);
            RefreshAll();
        }
        m_Ui.SetToast(result.message, !result.ok, ImGui::GetTime());
    };

    m_Actions.launchEditorFallbackConfirmed = [this]() {
        const ProjectInfo project = m_Ui.pendingEditorProject;
        const EditorExeResolution resolved = m_Ui.pendingEditorResolution;
        const LaunchResult result = Launcher::LaunchEditorResolved(project, m_Ui.settings, resolved);
        if (result.ok) {
            AddOrTouchRecent(project.dir, project.name);
            RefreshAll();
        }
        m_Ui.SetToast(result.message, !result.ok, ImGui::GetTime());
    };

    m_Actions.detectEditorVersion = [this]() {
        // 诊断（P3）：检测「选中项目实际会使用的编辑器」——快照含编辑器时是快照内 exe，
        // 回退时才是全局兜底 editorExe；与项目 SDK 版本比对（仅提示，不做启动硬闸）。
        // 修复：此前恒测兜底 editorExe，导致用快照编辑器的项目（如最新 SDK 的快照）被误判不一致。
        std::string exe = m_Ui.settings.editorExe;
        std::string editorLabel = "兜底编辑器";
        bool isFallback = true;
        std::string expected;
        std::string expectedLabel = "所选 SDK";
        const ProjectInfo* project = SelectedProject(m_Ui);
        if (project != nullptr && project->valid) {
            const EditorExeResolution resolved = Launcher::ResolveEditorExe(*project, m_Ui.settings);
            exe = resolved.exePath;
            switch (resolved.source) {
            case EditorExeSource::Snapshot:
                editorLabel = "快照编辑器";
                isFallback = false;
                break;
            case EditorExeSource::Embedded:
                editorLabel = "embed 编辑器";
                isFallback = false;
                break;
            case EditorExeSource::FallbackGlobal:
                editorLabel = "兜底编辑器";
                isFallback = true;
                break;
            }
            if (project->sdkOk) {
                expected = project->sdkVersion;
                expectedLabel = "选中项目 " + project->name + " 的 SDK";
            }
        } else if (const SdkVersionInfo* sdk = SelectedSdk(m_Ui); sdk != nullptr) {
            expected = sdk->version;
        }
        std::string version;
        std::string error;
        const bool queried = Launcher::QueryEditorVersion(exe, version, error);
        const EditorVersionCheck check = Launcher::EvaluateEditorVersion(
            queried ? version : std::string(), queried ? std::string() : error, exe, editorLabel,
            expected, expectedLabel, isFallback);
        m_Ui.editorVersionMismatch = check.mismatch;
        m_Ui.editorVersionMessage = check.message;
        if (check.mismatch) {
            GS_LOG_WARN("管理器: {}", m_Ui.editorVersionMessage);
        } else {
            GS_LOG_INFO("管理器: {}", m_Ui.editorVersionMessage);
        }
        m_Ui.SetToast(m_Ui.editorVersionMessage, m_Ui.editorVersionMismatch, ImGui::GetTime());
    };

    // ---- P5 升级迁移（单向 低 → 高；弹窗状态存 m_Ui.migration）----
    m_Actions.requestMigrateProject = [this](const ProjectInfo& project) {
        if (m_Ui.sdkVersions.empty()) {
            m_Ui.SetToast("registry 中没有可用的 SDK 快照版本，无法升级（请先在「引擎版本」页发布）",
                          true, ImGui::GetTime());
            return;
        }
        MigrationDialog dlg;
        dlg.batch = false;
        dlg.sourceVersion = project.sdkVersion;
        dlg.projectDirs = {project.dir};
        dlg.projectNames = {project.name};
        dlg.targets = m_Ui.sdkVersions;
        std::string currentVersion;
        std::string currentBuildDate;
        if (project.sdkOk) {
            currentVersion = project.sdkVersion;
            SdkVersionInfo current;
            if (SdkService::LoadSnapshotInfo(project.sdkPath, current)) {
                currentBuildDate = current.buildDate;
            }
        }
        int idx = MigrationService::DefaultTargetIndex(dlg.targets, currentVersion, currentBuildDate);
        if (idx < 0 && !currentVersion.empty()) {
            // 没有更新的版本可升级：默认停在当前版本（提示「无需迁移」），而不是误选一个降级目标
            for (int i = 0; i < static_cast<int>(dlg.targets.size()); ++i) {
                if (dlg.targets[static_cast<std::size_t>(i)].version == currentVersion) {
                    idx = i;
                    break;
                }
            }
        }
        if (idx < 0) {
            idx = 0;
            for (int i = 0; i < static_cast<int>(dlg.targets.size()); ++i) {
                if (dlg.targets[static_cast<std::size_t>(i)].version != project.sdkVersion) {
                    idx = i;
                    break;
                }
            }
        }
        dlg.targetIndex = idx;
        m_Ui.migration = std::move(dlg);
        UpdateMigrationPreview();
        m_Ui.modal = ManagerModal::MigrateProject;
        m_Ui.modalPopupOpened = false;
        GS_LOG_INFO("管理器: 打开升级 SDK 弹窗: {}（当前 {}，默认目标 {}）", project.dir,
                    project.sdkVersion, m_Ui.migration.targets[static_cast<std::size_t>(idx)].version);
    };

    m_Actions.requestBatchMigrate = [this]() {
        const SdkVersionInfo* sdk = SelectedSdk(m_Ui);
        if (sdk == nullptr) {
            return;
        }
        if (m_Ui.sdkVersions.empty()) {
            m_Ui.SetToast("registry 中没有可用的 SDK 快照版本", true, ImGui::GetTime());
            return;
        }
        const std::vector<std::string> refs =
            ProjectService::FindReferencing(m_Ui.settings, m_Ui.recent, sdk->version);
        if (refs.empty()) {
            m_Ui.SetToast("没有项目引用版本 " + sdk->version, true, ImGui::GetTime());
            return;
        }
        MigrationDialog dlg;
        dlg.batch = true;
        dlg.sourceVersion = sdk->version;
        dlg.projectDirs = refs;
        dlg.projectNames.reserve(refs.size());
        for (const std::string& dir : refs) {
            if (const ProjectInfo* p = FindProject(m_Ui, dir)) {
                dlg.projectNames.push_back(p->name);
            } else {
                dlg.projectNames.push_back(ProjectService::Load(dir, m_Ui.settings).name);
            }
        }
        dlg.targets = m_Ui.sdkVersions;
        int idx = MigrationService::DefaultTargetIndex(dlg.targets, sdk->version, sdk->buildDate);
        if (idx < 0) {
            idx = 0;
            // 没有更新的版本可升级：默认停在当前版本（提示「无需迁移」）
            for (int i = 0; i < static_cast<int>(dlg.targets.size()); ++i) {
                if (dlg.targets[static_cast<std::size_t>(i)].version == sdk->version) {
                    idx = i;
                    break;
                }
            }
        }
        dlg.targetIndex = idx;
        const std::string srcVersion = sdk->version;
        m_Ui.migration = std::move(dlg);
        UpdateMigrationPreview();
        m_Ui.modal = ManagerModal::BatchMigrate;
        m_Ui.modalPopupOpened = false;
        GS_LOG_INFO("管理器: 打开批量升级弹窗: 源版本 {}，引用项目 {} 个，默认目标 {}", srcVersion,
                    refs.size(), m_Ui.migration.targets[static_cast<std::size_t>(idx)].version);
    };

    m_Actions.migrationPreview = [this]() { UpdateMigrationPreview(); };

    m_Actions.startMigration = [this]() {
        MigrationDialog& dlg = m_Ui.migration;
        if (dlg.eligibleDirs.empty() || dlg.targets.empty() || dlg.targetIndex < 0 ||
            static_cast<std::size_t>(dlg.targetIndex) >= dlg.targets.size()) {
            m_Ui.SetToast("没有可迁移的项目", true, ImGui::GetTime());
            return;
        }
        if (dlg.job != nullptr && dlg.job->running) {
            return;
        }
        if (m_MigrationThread.joinable()) {
            m_MigrationThread.join();
        }
        auto job = std::make_shared<MigrationJob>();
        dlg.job = job;
        dlg.jobHandled = false;
        const SdkVersionInfo target = dlg.targets[static_cast<std::size_t>(dlg.targetIndex)];
        const std::vector<std::string> dirs = dlg.eligibleDirs;
        const ManagerSettings settingsCopy = m_Ui.settings;
        GS_LOG_INFO("管理器: 开始 SDK 迁移 → {}（{} 个项目）", target.version, dirs.size());
        m_MigrationThread = std::thread([job, dirs, target, settingsCopy]() {
            auto push = [&job](const std::string& line) {
                {
                    std::lock_guard<std::mutex> lock(job->mutex);
                    job->lines.push_back(line);
                }
                GS_LOG_INFO("migrate| {}", line);
            };
            int okCount = 0;
            int failCount = 0;
            for (const std::string& dir : dirs) {
                const ProjectInfo project = ProjectService::Load(dir, settingsCopy);
                push("== " + project.name + "（" + dir + "）: " + project.sdkVersion + " → " +
                     target.version);
                const MigrationResult result =
                    MigrationService::Migrate(project, target, settingsCopy, push);
                if (result.ok) {
                    ++okCount;
                } else {
                    ++failCount;
                }
                push((result.ok ? "[成功] " : "[失败] ") + result.message);
            }
            std::lock_guard<std::mutex> lock(job->mutex);
            job->succeeded = okCount;
            job->failed = failCount;
            job->ok = failCount == 0 && okCount > 0;
            job->summary = "成功 " + std::to_string(okCount) + " 个，失败 " + std::to_string(failCount) +
                           " 个";
            if (failCount > 0) {
                job->summary += "（失败项目已回滚到迁移前状态）";
            }
            job->running = false;
        });
        m_Ui.modal = ManagerModal::MigrationProgress;
        m_Ui.modalPopupOpened = false;
    };

    m_Actions.migrationJobDismissed = [this]() {
        const std::shared_ptr<MigrationJob> job = m_Ui.migration.job;
        RefreshAll();
        if (job != nullptr) {
            std::lock_guard<std::mutex> lock(job->mutex);
            const bool ok = !job->running && job->ok;
            m_Ui.SetToast("SDK 迁移结束：" + job->summary, !ok, ImGui::GetTime());
        }
        m_Ui.migration.job.reset();
        m_Ui.migration.jobHandled = true;
    };

    m_Actions.openFolder = [this](const ProjectInfo& project) {
        std::string error;
        if (!Launcher::OpenFolder(project.dir, error)) {
            m_Ui.SetToast(error, true, ImGui::GetTime());
        } else {
            m_Ui.SetToast("已在资源管理器中打开: " + project.dir, false, ImGui::GetTime());
        }
    };

    m_Actions.exitApp = [this]() {
        if (m_Ctx != nullptr) {
            m_Ctx->window.RequestClose();
        }
    };
}

void ManagerLayer::SyncEditBuffers() {
    CopyToBuffer(m_Ui.editEngineDir, sizeof(m_Ui.editEngineDir), m_Ui.settings.engineDir);
    CopyToBuffer(m_Ui.editSdkRepo, sizeof(m_Ui.editSdkRepo), m_Ui.settings.sdkRepo);
    CopyToBuffer(m_Ui.editProjectsDir, sizeof(m_Ui.editProjectsDir), m_Ui.settings.projectsDir);
    CopyToBuffer(m_Ui.editEditorExe, sizeof(m_Ui.editEditorExe), m_Ui.settings.editorExe);
    m_Ui.editEditorApi = m_Ui.settings.editorApi;
    if (m_Ui.newLocation[0] == '\0') {
        CopyToBuffer(m_Ui.newLocation, sizeof(m_Ui.newLocation), m_Ui.settings.projectsDir);
    }
    m_Ui.sdkRefForIndex = -1; // 「引用该版本的项目」缓存失效
}

void ManagerLayer::RefreshAll() {
    m_Ui.settings.Normalize();
    m_Ui.projects = ProjectService::Scan(m_Ui.settings, m_Ui.recent);
    m_Ui.sdkVersions = SdkService::LoadRegistry(m_Ui.settings.sdkRepo);
    m_Ui.templates = ProjectService::ListTemplates(m_Ui.settings);

    if (m_Ui.newTemplateIndex < 0 ||
        static_cast<std::size_t>(m_Ui.newTemplateIndex) >= m_Ui.templates.size()) {
        m_Ui.newTemplateIndex = 0;
    }

    if (m_Ui.selectedSdkIndex < 0 ||
        static_cast<std::size_t>(m_Ui.selectedSdkIndex) >= m_Ui.sdkVersions.size()) {
        m_Ui.selectedSdkIndex = 0;
    }
    if (m_Ui.newSdkIndex < 0 ||
        static_cast<std::size_t>(m_Ui.newSdkIndex) >= m_Ui.sdkVersions.size()) {
        m_Ui.newSdkIndex = 0;
    }
    if (!m_Ui.selectedProjectDir.empty() &&
        FindProject(m_Ui, m_Ui.selectedProjectDir) == nullptr) {
        m_Ui.selectedProjectDir.clear();
    }
    if (m_Ui.newLocation[0] == '\0') {
        CopyToBuffer(m_Ui.newLocation, sizeof(m_Ui.newLocation), m_Ui.settings.projectsDir);
    }
}

void ManagerLayer::UpdateMigrationPreview() {
    MigrationDialog& dlg = m_Ui.migration;
    dlg.previewedTarget = dlg.targetIndex;
    dlg.blocker.clear();
    dlg.hasDiff = false;
    dlg.diffHasDanger = false;
    dlg.diff = MigrationDiff{};
    dlg.projectLines.clear();
    dlg.eligibleDirs.clear();
    if (dlg.targets.empty() || dlg.targetIndex < 0 ||
        static_cast<std::size_t>(dlg.targetIndex) >= dlg.targets.size()) {
        dlg.blocker = "registry 中没有可用的 SDK 快照版本（请先在「引擎版本」页发布）。";
        return;
    }
    const SdkVersionInfo& target = dlg.targets[static_cast<std::size_t>(dlg.targetIndex)];
    const std::string targetDir = JoinPath(m_Ui.settings.sdkRepo, target.version);
    if (!dlg.batch) {
        if (dlg.projectDirs.empty()) {
            dlg.blocker = "未指定项目";
            return;
        }
        const ProjectInfo project = ProjectService::Load(dlg.projectDirs[0], m_Ui.settings);
        std::string reason;
        if (!MigrationService::CheckMigratable(project, target, m_Ui.settings, reason)) {
            dlg.blocker = reason;
            return;
        }
        MigrationDiff diff;
        std::string error;
        if (!MigrationService::BuildDiff(project.sdkPath, targetDir, diff, error)) {
            dlg.blocker = "差异报告生成失败: " + error;
            return;
        }
        dlg.diff = std::move(diff);
        dlg.hasDiff = true;
        dlg.diffHasDanger = dlg.diff.HasDanger();
        dlg.eligibleDirs = dlg.projectDirs;
        return;
    }
    for (std::size_t i = 0; i < dlg.projectDirs.size(); ++i) {
        const ProjectInfo project = ProjectService::Load(dlg.projectDirs[i], m_Ui.settings);
        const std::string name = i < dlg.projectNames.size() ? dlg.projectNames[i] : project.name;
        std::string reason;
        if (!MigrationService::CheckMigratable(project, target, m_Ui.settings, reason)) {
            dlg.projectLines.push_back(name + "：跳过（" + reason + "）");
        } else {
            dlg.projectLines.push_back(name + "：可升级 " + project.sdkVersion + " → " +
                                       target.version);
            dlg.eligibleDirs.push_back(dlg.projectDirs[i]);
        }
    }
    if (dlg.eligibleDirs.empty()) {
        dlg.blocker = "没有可升级的项目：各项目均被拦截（原因见上方逐项目列表）。";
        return;
    }
    const std::string sourceDir = JoinPath(m_Ui.settings.sdkRepo, dlg.sourceVersion);
    MigrationDiff diff;
    std::string error;
    if (!MigrationService::BuildDiff(sourceDir, targetDir, diff, error)) {
        dlg.blocker = "差异报告生成失败: " + error;
        return;
    }
    dlg.diff = std::move(diff);
    dlg.hasDiff = true;
    dlg.diffHasDanger = dlg.diff.HasDanger();
}

void ManagerLayer::AddOrTouchRecent(const std::string& dir, const std::string& name) {
    const std::string normalized = NormalizePath(dir);
    m_Ui.recent.erase(
        std::remove_if(m_Ui.recent.begin(), m_Ui.recent.end(),
                       [&](const RecentProject& e) { return e.path == normalized; }),
        m_Ui.recent.end());
    RecentProject entry;
    entry.path = normalized;
    entry.name = name;
    entry.lastOpened = ProjectService::NowIso8601();
    m_Ui.recent.insert(m_Ui.recent.begin(), std::move(entry));
    if (m_Ui.recent.size() > 20) {
        m_Ui.recent.resize(20);
    }
    (void)RecentStore::Save(m_Ui.recentPath, m_Ui.recent);
}

void ManagerLayer::RemoveRecent(const std::string& dir) {
    const std::string normalized = NormalizePath(dir);
    const std::size_t before = m_Ui.recent.size();
    m_Ui.recent.erase(
        std::remove_if(m_Ui.recent.begin(), m_Ui.recent.end(),
                       [&](const RecentProject& e) { return e.path == normalized; }),
        m_Ui.recent.end());
    if (m_Ui.recent.size() != before && !m_Ui.recentPath.empty()) {
        (void)RecentStore::Save(m_Ui.recentPath, m_Ui.recent);
    }
}

void ManagerLayer::OnAttach(EngineContext& ctx) {
    Layer::OnAttach(ctx);
    m_Ui.exeDir = ImGuiBackend::ExeDirectory();
    m_Ui.settingsPath = JoinPath(m_Ui.exeDir, "manager.settings.json");
    m_Ui.recentPath = JoinPath(m_Ui.exeDir, "recent_projects.json");
    m_Ui.settings = ManagerSettings::Load(m_Ui.settingsPath);
    m_Ui.recent = RecentStore::Load(m_Ui.recentPath);
    SyncEditBuffers();

    const std::string fontPath =
        JoinPath(m_Ui.settings.engineDir, "assets/fonts/NotoSansSC-Regular.otf");
    if (!m_ImGui.Init(ctx, fontPath)) {
        GS_LOG_ERROR("管理器: ImGui 后端初始化失败，界面不可用");
        return;
    }

    BindActions();
    ctx.window.SetRawEventListener(&ImGuiBackend::OnRawEvent, nullptr);
    RefreshAll();
    m_Ready = true;
    GS_LOG_INFO("管理器就绪 | engineDir={} sdkRepo={} projectsDir={} editorApi={} | 项目 {} 个，SDK 版本 {} 个",
                m_Ui.settings.engineDir, m_Ui.settings.sdkRepo, m_Ui.settings.projectsDir,
                m_Ui.settings.editorApi, m_Ui.projects.size(), m_Ui.sdkVersions.size());
}

void ManagerLayer::OnDetach() {
    GS_LOG_INFO("管理器: 正在退出");
    if (m_PublishThread.joinable()) {
        GS_LOG_INFO("管理器: 等待发布任务结束...");
        m_PublishThread.join();
    }
    if (m_MigrationThread.joinable()) {
        GS_LOG_INFO("管理器: 等待迁移任务结束...");
        m_MigrationThread.join();
    }
    // 持久化（方案书 §6.2：退出写出、启动恢复）
    if (!m_Ui.settingsPath.empty()) {
        m_Ui.settings.Normalize();
        (void)m_Ui.settings.Save(m_Ui.settingsPath);
    }
    if (!m_Ui.recentPath.empty()) {
        (void)RecentStore::Save(m_Ui.recentPath, m_Ui.recent);
    }
    if (m_Ctx != nullptr) {
        m_Ctx->window.SetRawEventListener(nullptr, nullptr);
    }
    m_ImGui.Shutdown();
    m_Ready = false;
    GS_LOG_INFO("管理器: 已退出并保存状态");
    Layer::OnDetach();
}

void ManagerLayer::OnUpdate(float dt) {
    (void)dt;
    if (m_Ui.publishJob != nullptr && !m_Ui.publishHandled) {
        bool running = true;
        bool ok = false;
        int exitCode = -1;
        {
            std::lock_guard<std::mutex> lock(m_Ui.publishJob->mutex);
            running = m_Ui.publishJob->running;
            ok = m_Ui.publishJob->ok;
            exitCode = m_Ui.publishJob->exitCode;
        }
        if (!running) {
            m_Ui.publishHandled = true;
            RefreshAll();
            if (ok) {
                m_Ui.SetToast("SDK 发布完成（exit=0）", false, ImGui::GetTime());
            } else {
                m_Ui.SetToast("SDK 发布失败（exit=" + std::to_string(exitCode) +
                                  "），详见发布输出与日志",
                              true, ImGui::GetTime());
            }
        }
    }
    if (m_Ui.migration.job != nullptr && !m_Ui.migration.jobHandled) {
        bool running = true;
        {
            std::lock_guard<std::mutex> lock(m_Ui.migration.job->mutex);
            running = m_Ui.migration.job->running;
        }
        if (!running) {
            m_Ui.migration.jobHandled = true;
            RefreshAll();
        }
    }
}

void ManagerLayer::OnRender() {
    if (!m_Ready || m_Ctx == nullptr) {
        return;
    }
    m_Ctx->device.SetViewport(m_Ctx->windowSize);
    m_Ctx->device.SetClearColor(Color{0.075f, 0.082f, 0.098f, 1.0f});
    m_Ctx->device.Clear();

    if (!m_ImGui.BeginFrame()) {
        return;
    }

    MainMenuBar::Draw(m_Ui, m_Actions);

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    constexpr float kStatusBarHeight = 28.0f;
    const ImVec2 mainPos = viewport->WorkPos;
    const ImVec2 mainSize(viewport->WorkSize.x,
                          viewport->WorkSize.y > kStatusBarHeight + 80.0f
                              ? viewport->WorkSize.y - kStatusBarHeight
                              : viewport->WorkSize.y);
    ImGui::SetNextWindowPos(mainPos);
    ImGui::SetNextWindowSize(mainSize);
    constexpr ImGuiWindowFlags kMainWindowFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##manager_main", nullptr, kMainWindowFlags)) {
        // 在帧首取走并清除切换请求：页签回调（如创建成功）本帧内新设置的请求留到下一帧生效。
        const bool tabRequest = m_Ui.tabRequest;
        m_Ui.tabRequest = false;
        if (ImGui::BeginTabBar("##manager_tabs")) {
            if (ImGui::BeginTabItem(
                    "项目",
                    nullptr,
                    (tabRequest && m_Ui.tab == ManagerTab::Projects)
                        ? ImGuiTabItemFlags_SetSelected
                        : 0)) {
                m_Ui.tab = ManagerTab::Projects;
                DrawProjectsTab(m_Ui, m_Actions);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(
                    "新建项目",
                    nullptr,
                    (tabRequest && m_Ui.tab == ManagerTab::NewProject)
                        ? ImGuiTabItemFlags_SetSelected
                        : 0)) {
                m_Ui.tab = ManagerTab::NewProject;
                DrawNewProjectTab(m_Ui, m_Actions);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(
                    "引擎版本",
                    nullptr,
                    (tabRequest && m_Ui.tab == ManagerTab::Sdk)
                        ? ImGuiTabItemFlags_SetSelected
                        : 0)) {
                m_Ui.tab = ManagerTab::Sdk;
                DrawSdkTab(m_Ui, m_Actions);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(
                    "设置",
                    nullptr,
                    (tabRequest && m_Ui.tab == ManagerTab::Settings)
                        ? ImGuiTabItemFlags_SetSelected
                        : 0)) {
                m_Ui.tab = ManagerTab::Settings;
                DrawSettingsTab(m_Ui, m_Actions);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();

    // 底部状态栏（toast 6 秒后回落到就绪摘要）
    const ImVec2 statusPos(viewport->WorkPos.x,
                           viewport->WorkPos.y + viewport->WorkSize.y - kStatusBarHeight);
    ImGui::SetNextWindowPos(statusPos);
    ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, kStatusBarHeight));
    constexpr ImGuiWindowFlags kStatusFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##manager_status", nullptr, kStatusFlags)) {
        const double now = ImGui::GetTime();
        if (!m_Ui.toast.empty() && now < m_Ui.toastExpire) {
            ImGui::PushStyleColor(ImGuiCol_Text, m_Ui.toastError ? kErrorColor : kOkColor);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(m_Ui.toast.c_str());
            ImGui::PopStyleColor();
        } else {
            char summary[512] = {};
            std::snprintf(summary, sizeof(summary),
                          "就绪 | 项目 %zu 个 | SDK 版本 %zu 个 | 设置 %s", m_Ui.projects.size(),
                          m_Ui.sdkVersions.size(), m_Ui.settingsPath.c_str());
            widgets::HintText(summary);
        }
    }
    ImGui::End();

    widgets::DrawModals(m_Ui, m_Actions);

    m_ImGui.EndFrame();
}

} // namespace gs::manager
