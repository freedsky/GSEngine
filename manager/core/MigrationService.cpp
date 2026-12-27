#include "manager/core/MigrationService.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "manager/core/PathUtil.h"
#include "platform/FileSystem.h"

namespace gs::manager {
namespace {

std::string LowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool IsSafeVersionToken(const std::string& version) {
    if (version.empty() || version.size() > 64 || version == "." || version == "..") {
        return false;
    }
    for (const char c : version) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool IsHeaderPath(const std::string& path) {
    const std::string lower = LowerAscii(path);
    return lower.rfind("include/", 0) == 0 || lower.rfind("include\\", 0) == 0;
}

std::string CategoryOf(const std::string& path) {
    const std::string lower = LowerAscii(path);
    if (lower.rfind("include/", 0) == 0) {
        return "header";
    }
    if (lower.rfind("lib/", 0) == 0) {
        return "lib";
    }
    if (lower.rfind("bin/", 0) == 0) {
        return "bin";
    }
    if (lower.rfind("assets/", 0) == 0) {
        return "assets";
    }
    return "other";
}

// buildDate 归一：ISO8601 取前 19 字符（YYYY-MM-DDTHH:MM:SS，忽略时区后缀；发布脚本统一写本地时间 +08:00）。
std::string NormalizedBuildDate(const std::string& buildDate) {
    if (buildDate.size() < 19) {
        return buildDate;
    }
    return buildDate.substr(0, 19);
}

std::string ParentDir(const std::string& normalizedPath) {
    const std::size_t slash = normalizedPath.find_last_of('/');
    return slash == std::string::npos ? std::string{} : normalizedPath.substr(0, slash);
}

std::string FileName(const std::string& normalizedPath) {
    const std::size_t slash = normalizedPath.find_last_of('/');
    return slash == std::string::npos ? normalizedPath : normalizedPath.substr(slash + 1);
}

std::vector<std::string> SplitSegments(const std::string& normalizedPath) {
    std::vector<std::string> segments;
    std::size_t start = 0;
    while (start <= normalizedPath.size()) {
        const std::size_t slash = normalizedPath.find('/', start);
        if (slash == std::string::npos) {
            segments.push_back(normalizedPath.substr(start));
            break;
        }
        segments.push_back(normalizedPath.substr(start, slash - start));
        start = slash + 1;
    }
    return segments;
}

// 与 create_project.ps1 的 Get-RelativeOrAbsolute 同口径：同盘给相对路径，跨盘给绝对路径，
// 末尾补 '\'（vcxproj 的 GSSDK_DIR 写法）。
std::string ComputeSdkDirValue(const std::string& vcxprojDir, const std::string& snapshotDir) {
    const std::string from = NormalizePath(AbsolutePath(vcxprojDir));
    const std::string to = NormalizePath(AbsolutePath(snapshotDir));
    std::string value = to;
    const bool sameDrive = from.size() >= 2 && to.size() >= 2 && from[1] == ':' && to[1] == ':' &&
                           LowerAscii(from.substr(0, 2)) == LowerAscii(to.substr(0, 2));
    if (sameDrive) {
        const std::vector<std::string> as = SplitSegments(from);
        const std::vector<std::string> bs = SplitSegments(to);
        std::size_t common = 0;
        while (common < as.size() && common < bs.size() &&
               LowerAscii(as[common]) == LowerAscii(bs[common])) {
            ++common;
        }
        if (common > 0 && common < as.size()) {
            std::string rel;
            for (std::size_t i = common; i < as.size(); ++i) {
                rel += "..";
                if (i + 1 < as.size()) {
                    rel += "/";
                }
            }
            for (std::size_t i = common; i < bs.size(); ++i) {
                rel += "/";
                rel += bs[i];
            }
            value = rel;
        }
    }
    for (char& c : value) {
        if (c == '/') {
            c = '\\';
        }
    }
    if (value.empty() || value.back() != '\\') {
        value.push_back('\\');
    }
    return value;
}

// 改写 vcxproj 里所有 <GSSDK_DIR>…</GSSDK_DIR> 的值；无该标签返回 false。
bool ReplaceSdkDirTags(std::string& text, const std::string& newValue) {
    const std::string openTag = "<GSSDK_DIR>";
    const std::string closeTag = "</GSSDK_DIR>";
    bool foundAny = false;
    std::size_t searchFrom = 0;
    while (true) {
        const std::size_t start = text.find(openTag, searchFrom);
        if (start == std::string::npos) {
            break;
        }
        const std::size_t valueStart = start + openTag.size();
        const std::size_t finish = text.find(closeTag, valueStart);
        if (finish == std::string::npos) {
            break;
        }
        text.replace(valueStart, finish - valueStart, newValue);
        searchFrom = valueStart + newValue.size() + closeTag.size();
        foundAny = true;
    }
    return foundAny;
}

std::string RewriteJsonSdkField(const std::string& projectJsonText, const std::string& newRef,
                                bool& ok) {
    ok = false;
    nlohmann::json root = nlohmann::json::parse(projectJsonText, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return {};
    }
    root["sdk"] = newRef;
    ok = true;
    return root.dump(2);
}

// 递归枚举项目里的 .vcxproj（跳过 embed 快照与编译/隐藏目录），返回绝对规范化路径（'/' 分隔）。
std::vector<std::string> FindVcxprojFiles(const std::string& projectDir) {
    std::vector<std::string> result;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(
        ToFsPath(projectDir), std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (!ec && it != end) {
        std::error_code entryEc;
        if (it->is_directory(entryEc) && !entryEc) {
            const std::string name = LowerAscii(WideToUtf8(it->path().filename().wstring()));
            if (name == "engine-sdk" || name == "build" || name == ".vs" || name == ".editor" ||
                name == ".git" || name == "obj" || name == "engine-sdk.migrating-old") {
                it.disable_recursion_pending();
            }
        } else if (it->is_regular_file(entryEc) && !entryEc) {
            const std::string name = LowerAscii(WideToUtf8(it->path().filename().wstring()));
            if (name.size() > 8 && name.compare(name.size() - 8, 8, ".vcxproj") == 0) {
                result.push_back(FromFsPath(it->path()));
            }
        }
        it.increment(ec);
    }
    std::sort(result.begin(), result.end());
    return result;
}

// 项目根目录下的主 vcxproj：优先 <项目名>.vcxproj，否则取根目录下首个 .vcxproj。
std::string ChooseRootVcxproj(const std::string& projectDir, const std::string& projectName) {
    const std::string preferred = JoinPath(projectDir, projectName + ".vcxproj");
    if (IsRegularFile(preferred)) {
        return preferred;
    }
    if (!IsDirectory(projectDir)) {
        return {};
    }
    std::error_code ec;
    std::filesystem::directory_iterator it(ToFsPath(projectDir),
                                           std::filesystem::directory_options::skip_permission_denied,
                                           ec);
    const std::filesystem::directory_iterator end;
    std::vector<std::string> roots;
    while (!ec && it != end) {
        std::error_code entryEc;
        if (it->is_regular_file(entryEc) && !entryEc) {
            const std::string name = LowerAscii(WideToUtf8(it->path().filename().wstring()));
            if (name.size() > 8 && name.compare(name.size() - 8, 8, ".vcxproj") == 0) {
                roots.push_back(FromFsPath(it->path()));
            }
        }
        it.increment(ec);
    }
    std::sort(roots.begin(), roots.end());
    return roots.empty() ? std::string{} : roots.front();
}

struct CommandCapture {
    bool started = false;
    int exitCode = -1;
    std::string output;
};

CommandCapture CaptureCommand(const std::string& commandLine, const std::string& workingDir) {
    CommandCapture capture;
    capture.started = SdkService::RunCommand(
        commandLine, workingDir,
        [&capture](const std::string& line) {
            capture.output += line;
            capture.output.push_back('\n');
        },
        &capture.exitCode);
    return capture;
}

// 预迁移备份：项目在 git 仓库内则开 migrate/<target> 分支；返回是否成功建立分支。
// 失败不视为致命错误（回退到文件备份，见 Migrate）。
bool TryCreateGitMigrationBranch(const std::string& projectDir, const std::string& targetVersion,
                                 const std::function<void(const std::string&)>& emit) {
    // 只认「项目自己就是 git 仓库」（项目根目录含 .git 目录或 gitdir 文件）。
    // 项目若只是位于某个更大仓库（如引擎仓库）里，不能替外层仓库切分支——那会改到别人仓库的 HEAD。
    const std::string projectGit = JoinPath(projectDir, ".git");
    if (!IsDirectory(projectGit) && !IsRegularFile(projectGit)) {
        return false;
    }
    const std::string quoted = "\"" + projectDir + "\"";
    const CommandCapture probe = CaptureCommand("git -C " + quoted + " rev-parse --is-inside-work-tree", projectDir);
    if (!probe.started) {
        return false;
    }
    if (probe.exitCode != 0 || probe.output.find("true") == std::string::npos) {
        return false;
    }
    const std::string base = "migrate/" + targetVersion;
    std::string branch = base;
    for (int suffix = 2; suffix <= 20; ++suffix) {
        const CommandCapture exists =
            CaptureCommand("git -C " + quoted + " rev-parse --verify refs/heads/" + branch, projectDir);
        if (!exists.started || exists.exitCode != 0) {
            break;
        }
        branch = base + "-" + std::to_string(suffix);
    }
    const CommandCapture created =
        CaptureCommand("git -C " + quoted + " checkout -b " + branch, projectDir);
    if (!created.started || created.exitCode != 0) {
        emit("警告: 创建 git 分支 " + branch + " 失败，改用文件备份");
        return false;
    }
    emit("已创建 git 分支 " + branch + "（迁移前状态；失败可 git checkout 原分支并恢复工作区）");
    return true;
}

enum class BuildOutcome { Passed, Failed, Skipped };

BuildOutcome VerifyBuild(const std::string& engineDir, const std::string& projectDir,
                         const std::string& rootVcxproj, const std::string& config,
                         std::string& skipReason,
                         const std::function<void(const std::string&)>& emit) {
    const std::string script = JoinPath(engineDir, "tools/vcxproj_build.py");
    if (!IsRegularFile(script)) {
        skipReason = "找不到构建脚本 " + script;
        return BuildOutcome::Skipped;
    }
    const std::string commandLine =
        "python \"" + script + "\" \"" + rootVcxproj + "\" -c " + config;
    emit("编译验证: " + commandLine);
    int exitCode = -1;
    const bool started = SdkService::RunCommand(
        commandLine, projectDir,
        [&emit](const std::string& line) { emit("  " + line); }, &exitCode);
    if (!started) {
        skipReason = "无法启动 python（PATH 中找不到？）";
        return BuildOutcome::Skipped;
    }
    if (exitCode == 0) {
        emit("编译验证通过（exit=0）");
        return BuildOutcome::Passed;
    }
    emit("编译验证失败（exit=" + std::to_string(exitCode) + "）");
    return BuildOutcome::Failed;
}

} // namespace

int MigrationService::CompareVersionOrder(const SdkVersionInfo& from, const SdkVersionInfo& to) {
    const std::string a = NormalizedBuildDate(from.buildDate);
    const std::string b = NormalizedBuildDate(to.buildDate);
    if (a.empty() || b.empty()) {
        return 0;
    }
    if (a < b) {
        return 1;
    }
    if (a > b) {
        return -1;
    }
    return 0;
}

const char* MigrationService::CategoryLabel(const std::string& category) {
    if (category == "header") {
        return "头文件";
    }
    if (category == "lib") {
        return "库";
    }
    if (category == "bin") {
        return "二进制";
    }
    if (category == "assets") {
        return "资源";
    }
    return "其它";
}

bool MigrationService::CheckMigratable(const ProjectInfo& project, const SdkVersionInfo& target,
                                       const ManagerSettings& settings, std::string& reason) {
    reason.clear();
    if (!project.valid) {
        reason = "项目无效：" + project.error;
        return false;
    }
    if (!project.sdkOk) {
        reason = "当前 SDK 不可用（" + project.sdkError +
                 "）：无法比对版本序与差异报告；请先恢复当前快照版本，或新建项目。";
        return false;
    }
    if (!IsSafeVersionToken(target.version)) {
        reason = "非法的目标版本号: " + target.version;
        return false;
    }
    const std::string targetDir = JoinPath(settings.sdkRepo, target.version);
    if (!IsDirectory(targetDir) || !IsRegularFile(JoinPath(targetDir, "sdk.json"))) {
        reason = "目标版本 " + target.version + " 的快照不可用（目录缺失或缺少 sdk.json）: " +
                 targetDir;
        return false;
    }
    if (target.version == project.sdkVersion) {
        reason = "目标版本与当前版本相同（" + target.version + "），无需迁移。";
        return false;
    }
    SdkVersionInfo current;
    if (!SdkService::LoadSnapshotInfo(project.sdkPath, current)) {
        reason = "当前快照 sdk.json 无法读取: " + project.sdkPath;
        return false;
    }
    SdkVersionInfo incoming = target;
    if (incoming.buildDate.empty()) {
        (void)SdkService::LoadSnapshotInfo(targetDir, incoming);
    }
    if (NormalizedBuildDate(current.buildDate).empty() ||
        NormalizedBuildDate(incoming.buildDate).empty()) {
        reason = "无法判定版本序（缺少 buildDate）: " + project.sdkVersion + " → " + target.version;
        return false;
    }
    if (CompareVersionOrder(current, incoming) <= 0) {
        reason = "不支持降级：" + target.version + "（构建于 " + incoming.buildDate + "）不晚于当前 " +
                 project.sdkVersion + "（构建于 " + current.buildDate +
                 "）。机制上不可逆——高版本代码在旧快照的头/库下编译必然失败，且新编辑器保存过的"
                 "场景/存档旧版本无法反序列化；请选择更新的快照版本。";
        return false;
    }
    return true;
}

bool MigrationService::BuildDiff(const std::string& fromSdkDir, const std::string& toSdkDir,
                                 MigrationDiff& out, std::string& error) {
    out = MigrationDiff{};
    error.clear();
    std::map<std::string, std::string> fromFiles;
    std::map<std::string, std::string> toFiles;
    if (!SdkService::LoadSnapshotFiles(fromSdkDir, fromFiles, &error)) {
        error = "旧快照清单读取失败: " + error;
        return false;
    }
    if (!SdkService::LoadSnapshotFiles(toSdkDir, toFiles, &error)) {
        error = "新快照清单读取失败: " + error;
        return false;
    }
    SdkVersionInfo fromInfo;
    SdkVersionInfo toInfo;
    (void)SdkService::LoadSnapshotInfo(fromSdkDir, fromInfo);
    (void)SdkService::LoadSnapshotInfo(toSdkDir, toInfo);
    out.fromVersion = fromInfo.version;
    out.toVersion = toInfo.version;

    for (const auto& [path, hash] : toFiles) {
        if (path == "sdk.json") {
            continue;
        }
        const auto it = fromFiles.find(path);
        if (it == fromFiles.end()) {
            out.added.push_back(MigrationFileDiff{path, CategoryOf(path)});
        } else if (it->second != hash) {
            if (IsHeaderPath(path)) {
                out.changedHeaders.push_back(MigrationFileDiff{path, CategoryOf(path)});
            } else {
                out.changedRuntime.push_back(MigrationFileDiff{path, CategoryOf(path)});
            }
        }
    }
    for (const auto& [path, hash] : fromFiles) {
        if (path == "sdk.json") {
            continue;
        }
        if (toFiles.find(path) == toFiles.end()) {
            if (IsHeaderPath(path)) {
                out.removedHeaders.push_back(MigrationFileDiff{path, CategoryOf(path)});
            } else {
                out.removedRuntime.push_back(MigrationFileDiff{path, CategoryOf(path)});
            }
        }
    }
    return true;
}

int MigrationService::DefaultTargetIndex(const std::vector<SdkVersionInfo>& versions,
                                         const std::string& currentVersion,
                                         const std::string& currentBuildDate) {
    int best = -1;
    bool bestDirty = true;
    for (int i = 0; i < static_cast<int>(versions.size()); ++i) {
        const SdkVersionInfo& v = versions[static_cast<std::size_t>(i)];
        if (v.version.empty() || v.version == currentVersion || !v.dirExists || !v.snapshotValid) {
            continue;
        }
        if (!currentVersion.empty() && !NormalizedBuildDate(currentBuildDate).empty()) {
            SdkVersionInfo current;
            current.version = currentVersion;
            current.buildDate = currentBuildDate;
            if (CompareVersionOrder(current, v) <= 0) {
                continue;
            }
        }
        if (best < 0) {
            best = i;
            bestDirty = v.dirty;
            continue;
        }
        const SdkVersionInfo& chosen = versions[static_cast<std::size_t>(best)];
        if (bestDirty && !v.dirty) {
            best = i;
            bestDirty = false;
            continue;
        }
        if (!bestDirty && v.dirty) {
            continue;
        }
        if (CompareVersionOrder(chosen, v) > 0) {
            best = i;
            bestDirty = v.dirty;
        }
    }
    return best;
}

MigrationResult MigrationService::Migrate(const ProjectInfo& project, const SdkVersionInfo& target,
                                          const ManagerSettings& settings,
                                          const std::function<void(const std::string&)>& onLine) {
    MigrationResult result;
    result.projectDir = project.dir;
    result.fromVersion = project.sdkVersion;
    result.toVersion = target.version;
    auto emit = [&result, &onLine](const std::string& line) {
        result.lines.push_back(line);
        if (onLine) {
            onLine(line);
        }
    };
    GS_LOG_INFO("迁移服务: 开始 {} → {}（项目 {}）", project.sdkVersion, target.version, project.dir);

    std::string reason;
    if (!CheckMigratable(project, target, settings, reason)) {
        result.message = reason;
        emit("迁移被拒绝: " + reason);
        return result;
    }
    const std::string fromDir = project.sdkPath;
    const std::string toDir = JoinPath(settings.sdkRepo, target.version);
    MigrationDiff diff;
    std::string error;
    if (!BuildDiff(fromDir, toDir, diff, error)) {
        result.message = "差异报告生成失败: " + error;
        emit("失败: " + result.message);
        return result;
    }
    emit("差异报告 " + project.sdkVersion + " → " + target.version + "：新增 " +
         std::to_string(diff.added.size()) + "，头文件变化 " +
         std::to_string(diff.changedHeaders.size()) + "，高危(头文件删除) " +
         std::to_string(diff.removedHeaders.size()) + "，运行库/资源变化 " +
         std::to_string(diff.changedRuntime.size()) + "，非头文件移除 " +
         std::to_string(diff.removedRuntime.size()));
    for (std::size_t i = 0; i < diff.removedHeaders.size() && i < 20; ++i) {
        emit("  高危: 删除头文件 " + diff.removedHeaders[i].path);
    }
    if (diff.removedHeaders.size() > 20) {
        emit("  … 其余高危 " + std::to_string(diff.removedHeaders.size() - 20) + " 条见差异报告");
    }

    // ---- 原始文件（回滚依据）----
    const std::string projectJsonPath = JoinPath(project.dir, "project.json");
    const auto projectJsonText = gs::FileSystem::ReadText(projectJsonPath);
    if (!projectJsonText) {
        result.message = "无法读取 project.json: " + projectJsonPath;
        emit("失败: " + result.message);
        return result;
    }
    const std::string rootVcxproj = ChooseRootVcxproj(project.dir, project.name);
    struct VcxSnapshot {
        std::string path;
        std::string text;
        bool rewriteSdkDir = false;
    };
    std::vector<VcxSnapshot> vcxprojs;
    if (!project.embedded) {
        if (rootVcxproj.empty()) {
            result.message = "找不到项目 vcxproj（" + project.dir + "），无法切换 SDK 路径";
            emit("失败: " + result.message);
            return result;
        }
        for (const std::string& path : FindVcxprojFiles(project.dir)) {
            const auto text = gs::FileSystem::ReadText(path);
            if (!text) {
                if (path == rootVcxproj) {
                    result.message = "无法读取 vcxproj: " + path;
                    emit("失败: " + result.message);
                    return result;
                }
                continue;
            }
            const bool hasTag = text->find("<GSSDK_DIR>") != std::string::npos;
            if (!hasTag && path != rootVcxproj) {
                continue;
            }
            vcxprojs.push_back(VcxSnapshot{path, *text, hasTag});
        }
        bool rootHasTag = false;
        for (const VcxSnapshot& snap : vcxprojs) {
            if (snap.path == rootVcxproj && snap.rewriteSdkDir) {
                rootHasTag = true;
            }
        }
        if (!rootHasTag) {
            result.message = "项目 vcxproj 缺少 <GSSDK_DIR> 标签: " + rootVcxproj;
            emit("失败: " + result.message);
            return result;
        }
    }

    // ---- 预迁移备份：git 分支优先，否则文件备份 ----
    bool branchBackup = false;
    if (!project.embedded) {
        branchBackup = TryCreateGitMigrationBranch(project.dir, target.version, emit);
    }
    if (!branchBackup) {
        const std::string backupDir = JoinPath(project.dir, ".editor/migration-backup");
        if (CreateDirectories(backupDir)) {
            bool backupOk = gs::FileSystem::WriteText(JoinPath(backupDir, "project.json"),
                                                      *projectJsonText);
            const std::string prefix = project.dir + "/";
            for (const VcxSnapshot& snap : vcxprojs) {
                std::string rel = snap.path;
                if (rel.rfind(prefix, 0) == 0) {
                    rel = rel.substr(prefix.size());
                } else {
                    rel = FileName(snap.path);
                }
                std::replace(rel.begin(), rel.end(), '/', '_');
                backupOk = gs::FileSystem::WriteText(JoinPath(backupDir, rel), snap.text) && backupOk;
            }
            emit(backupOk ? ("已备份: " + backupDir + "（project.json 与 vcxproj 原始内容）")
                          : ("警告: 备份写入不完整: " + backupDir));
        } else {
            emit("警告: 无法创建备份目录: " + backupDir);
        }
    }
    if (project.embedded) {
        emit("embed 项目：旧 engine-sdk 先改名留作回滚，编译验证通过后再删除");
    }

    // ---- 执行改写 ----
    bool wroteProjectJson = false;
    bool renamedAside = false;
    const std::string oldEmbedDir = JoinPath(project.dir, "engine-sdk");
    const std::string asideDir = oldEmbedDir + ".migrating-old";

    auto rollback = [&]() {
        bool ok = true;
        if (project.embedded) {
            if (renamedAside) {
                ClearReadOnlyRecursive(oldEmbedDir);
                if (PathExists(oldEmbedDir) && !RemoveAll(oldEmbedDir)) {
                    ok = false;
                }
                if (!PathExists(oldEmbedDir)) {
                    std::error_code ec;
                    std::filesystem::rename(ToFsPath(asideDir), ToFsPath(oldEmbedDir), ec);
                    if (ec) {
                        ok = false;
                    }
                } else {
                    ok = false;
                }
            }
        } else {
            if (wroteProjectJson &&
                !gs::FileSystem::WriteText(projectJsonPath, *projectJsonText)) {
                ok = false;
            }
            for (const VcxSnapshot& snap : vcxprojs) {
                if (!snap.rewriteSdkDir) {
                    continue;
                }
                if (!gs::FileSystem::WriteText(snap.path, snap.text)) {
                    ok = false;
                }
            }
        }
        (void)RemoveAll(JoinPath(project.dir, "build/obj"));
        return ok;
    };

    if (!project.embedded) {
        bool jsonOk = false;
        const std::string newJson =
            RewriteJsonSdkField(*projectJsonText, "gs-sdk://" + target.version, jsonOk);
        if (!jsonOk || !gs::FileSystem::WriteText(projectJsonPath, newJson)) {
            result.message = "改写 project.json 的 sdk 字段失败";
            emit("失败: " + result.message);
            return result;
        }
        wroteProjectJson = true;
        emit("project.json: sdk → gs-sdk://" + target.version);
        bool allWritten = true;
        std::string failedFile;
        for (VcxSnapshot& snap : vcxprojs) {
            if (!snap.rewriteSdkDir) {
                continue;
            }
            const std::string value = ComputeSdkDirValue(ParentDir(snap.path), toDir);
            std::string newText = snap.text;
            if (!ReplaceSdkDirTags(newText, value) ||
                !gs::FileSystem::WriteText(snap.path, newText)) {
                allWritten = false;
                failedFile = snap.path;
                break;
            }
            emit("GSSDK_DIR → " + value + "（" + FileName(snap.path) + "）");
        }
        if (!allWritten) {
            result.rolledBack = rollback();
            result.message = "改写 vcxproj GSSDK_DIR 失败: " + failedFile +
                             (result.rolledBack ? "（已回滚）" : "（回滚未完全成功，请检查备份）");
            emit("失败: " + result.message);
            return result;
        }
    } else {
        if (PathExists(asideDir)) {
            emit("清理上次迁移残留: " + asideDir);
            ClearReadOnlyRecursive(asideDir);
            (void)RemoveAll(asideDir);
        }
        if (!IsDirectory(oldEmbedDir)) {
            result.message = "项目缺少 embed 快照目录: " + oldEmbedDir;
            emit("失败: " + result.message);
            return result;
        }
        std::error_code ec;
        std::filesystem::rename(ToFsPath(oldEmbedDir), ToFsPath(asideDir), ec);
        if (ec) {
            result.message = "无法重命名旧 embed 快照（文件被占用？）: " + oldEmbedDir;
            emit("失败: " + result.message);
            return result;
        }
        renamedAside = true;
        emit("重导出 embed 快照: " + toDir + " → " + oldEmbedDir + "（约 " +
             std::to_string(DirectorySize(toDir) / (1024 * 1024)) + " MB）");
        if (!CopyTree(toDir, oldEmbedDir)) {
            result.rolledBack = rollback();
            result.message = "复制目标快照到 engine-sdk 失败（磁盘空间/权限？）: " + toDir +
                             (result.rolledBack ? "（已回滚）" : "（回滚未完全成功，请检查 " + asideDir +
                                                                     "）");
            emit("失败: " + result.message);
            return result;
        }
        if (!MarkTreeReadOnly(oldEmbedDir)) {
            emit("警告: 部分 embed 文件未能设置只读属性（不影响使用）");
        }
    }

    // ---- 编译验证 ----
    const std::string buildObj = JoinPath(project.dir, "build/obj");
    if (IsDirectory(buildObj) && RemoveAll(buildObj)) {
        emit("已清理 build/obj（避免旧头文件缓存的 obj 混入验证）");
    }
    BuildOutcome outcome = BuildOutcome::Skipped;
    std::string skipReason;
    if (rootVcxproj.empty()) {
        skipReason = "未找到项目 .vcxproj";
    } else {
        outcome = VerifyBuild(settings.engineDir, project.dir, rootVcxproj, "Debug", skipReason,
                              emit);
    }
    if (outcome == BuildOutcome::Failed) {
        emit("编译验证失败，开始回滚…");
        result.rolledBack = rollback();
        result.ok = false;
        result.message = result.rolledBack
                             ? ("编译验证失败，已回滚到迁移前状态（" + project.sdkVersion + "）")
                             : "编译验证失败，且回滚未完全成功，请检查备份/旧快照目录并手工恢复";
        emit(result.message);
        GS_LOG_WARN("迁移服务: {} {}", project.dir, result.message);
        return result;
    }
    if (outcome == BuildOutcome::Skipped) {
        emit("编译验证未执行（" + skipReason + "）；请在 Visual Studio 中构建一次确认");
    }

    // ---- 成功收尾 ----
    if (project.embedded && renamedAside) {
        ClearReadOnlyRecursive(asideDir);
        if (RemoveAll(asideDir)) {
            emit("已删除旧 embed 快照: " + asideDir);
        } else {
            emit("警告: 旧 embed 快照未删除（请手工删除）: " + asideDir);
        }
    }
    result.ok = true;
    result.message = "SDK 升级完成: " + project.sdkVersion + " → " + target.version +
                     (outcome == BuildOutcome::Passed ? "（编译验证通过）" : "（未执行编译验证）");
    emit(result.message);
    GS_LOG_INFO("迁移服务: {} {}", project.dir, result.message);
    return result;
}

} // namespace gs::manager
