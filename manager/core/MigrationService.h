#pragma once

#include <functional>
#include <string>
#include <vector>

#include "manager/core/ProjectService.h"
#include "manager/core/SdkService.h"
#include "manager/core/SettingsStore.h"

namespace gs::manager {

// 差异报告中的一条文件差异。
struct MigrationFileDiff {
    std::string path;     // 相对快照根（如 include/gs/render/Light.h）
    std::string category; // header / lib / bin / assets / other
};

// 新旧快照差异报告（纯离线比对：两份 sdk.json 的 files SHA256 清单，不读其它文件内容）。
// 分级口径（方案书 P5）：
//   added          提示级：新增能力（新增文件）
//   changedHeaders 警告级：头文件哈希变化（既有 API 可能变动，需重编译验证）
//   removedHeaders 高危级：头文件删除（破坏性变更）
//   changedRuntime 警告级：lib / bin（编辑器 exe、DLL）/ assets 变化（行为差异）
//   removedRuntime 警告级：非头文件被移除
struct MigrationDiff {
    std::string fromVersion;
    std::string toVersion;
    std::vector<MigrationFileDiff> added;
    std::vector<MigrationFileDiff> changedHeaders;
    std::vector<MigrationFileDiff> removedHeaders;
    std::vector<MigrationFileDiff> changedRuntime;
    std::vector<MigrationFileDiff> removedRuntime;

    [[nodiscard]] int TotalChanges() const {
        return static_cast<int>(added.size() + changedHeaders.size() + removedHeaders.size() +
                                changedRuntime.size() + removedRuntime.size());
    }
    [[nodiscard]] bool HasDanger() const { return !removedHeaders.empty(); }
};

// 单项目迁移结果。
struct MigrationResult {
    bool ok = false;
    bool rolledBack = false;        // 失败时是否已恢复迁移前状态
    std::string projectDir;
    std::string fromVersion;
    std::string toVersion;
    std::string message;            // 一行摘要
    std::vector<std::string> lines; // 过程日志（差异摘要 / 备份 / 编译输出尾部等）
};

// 项目 SDK 升级迁移服务（方案书 P5：单向 低 → 高）。
// 前提共识：只支持升级。降级不提供工具——高版本代码在旧快照头/库下编译必然失败（机制天然拦截），
// 且新编辑器保存过的场景/存档旧版本无法反序列化（数据层不可逆）；拒绝时在原因里说明这两点。
// 纯逻辑层：只依赖 ProjectService / SdkService 的查询接口，不触碰 Launcher，不 include imgui。
class MigrationService {
public:
    // 版本序（以 registry/sdk.json 的 buildDate 为基准）：to 晚于 from 返回 1（升级方向），早于返回 -1，
    // 同版本/时间相同/缺失无法判定返回 0。不引入 git 祖先判定作为硬依赖。
    [[nodiscard]] static int CompareVersionOrder(const SdkVersionInfo& from, const SdkVersionInfo& to);

    // 能否把 project 迁移到 target（方向 + 目标可用性 + 当前 SDK 可用性）。
    // ok=true 时 reason 为空；否则 reason 为可直接展示的中文原因（降级含机制性解释）。
    [[nodiscard]] static bool CheckMigratable(const ProjectInfo& project, const SdkVersionInfo& target,
                                              const ManagerSettings& settings, std::string& reason);

    // 差异报告：比对 fromSdkDir 与 toSdkDir 两份 sdk.json 的 files 清单。
    [[nodiscard]] static bool BuildDiff(const std::string& fromSdkDir, const std::string& toSdkDir,
                                        MigrationDiff& out, std::string& error);

    // 默认目标版本下标（versions 为 registry 顺序）：最新的「非 dirty 且晚于当前版本」的可用快照；
    // 无非 dirty 候选时退而取最新的 dirty 升级候选；没有升级方向候选返回 -1。
    // currentVersion 为空（当前 SDK 不可用）时按「不设下界」处理；currentBuildDate 用于判序。
    [[nodiscard]] static int DefaultTargetIndex(const std::vector<SdkVersionInfo>& versions,
                                                const std::string& currentVersion,
                                                const std::string& currentBuildDate);

    // 分类标签（header → “头文件”，lib → “库”，bin → “二进制”，assets → “资源”，其余 “其它”）。
    [[nodiscard]] static const char* CategoryLabel(const std::string& category);

    // 执行单项目迁移（同步阻塞；界面层可放后台线程调用）：
    //   1) 预迁移备份：项目根目录含 .git（项目自身是 git 仓库）→ 开 migrate/<target> 分支；
    //      否则备份 project.json / vcxproj 到 <项目>/.editor/migration-backup/（不强制 git，
    //      也不改外层仓库的分支）；
    //   2) 执行：共享项目改写 project.json 的 sdk 字段 + vcxproj 的 GSSDK_DIR（按该 vcxproj 所在目录
    //      重算相对/绝对路径）；embed 项目把目标快照整目录重导出到 <项目>/engine-sdk（旧目录先改名
    //      留作回滚，不重新构建）；
    //   3) 清理 build/obj 后调用项目构建通道（python tools/vcxproj_build.py <vcxproj> -c Debug）编译验证；
    //   4) 失败回滚：恢复 project.json / vcxproj 原始内容，embed 删除新快照并恢复旧 engine-sdk；
    //      成功则下次「启动编辑器」自动命中新快照编辑器（P2 主路径）。
    // onLine 逐行回调过程日志（可为空）。
    [[nodiscard]] static MigrationResult Migrate(
        const ProjectInfo& project, const SdkVersionInfo& target, const ManagerSettings& settings,
        const std::function<void(const std::string&)>& onLine);
};

} // namespace gs::manager
