#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "manager/core/SettingsStore.h"

namespace gs::manager {

// 已注册的 SDK 版本信息（来自 gs-sdk/registry.json + 目录实际存在性）。
struct SdkVersionInfo {
    std::string version;
    std::string engineCommit;
    std::string engineBranch;
    std::string buildDate;
    std::string toolset;
    std::uint64_t sizeBytes = 0;
    bool dirty = false;
    bool hasEditor = false;    // 快照 bin/x64/<Cfg>/ 内是否含 GSEngineEditor.exe（旧快照缺省 false）
    bool dirExists = false;
    bool snapshotValid = false; // <sdkRepo>/<version>/sdk.json 存在可读
    std::vector<std::string> configurations;
};

// project.json "sdk" 字段的解析结果。
struct SdkRef {
    bool ok = false;
    std::string ref;     // 原始引用：gs-sdk://<ver> 或 local://engine-sdk
    std::string version; // 版本号；embed 时取快照 sdk.json 里的 version
    std::string dir;     // 解析后的快照目录绝对路径（'/' 分隔）
    bool embedded = false;
    std::string error;
};

struct SdkVerifyResult {
    int total = 0;
    int matched = 0;
    int mismatched = 0;
    int missing = 0;
    bool ok() const noexcept { return total > 0 && mismatched == 0 && missing == 0; }
};

// SDK 全局仓服务：registry 读写、引用解析、SHA256 校验、embed 锁定、删除版本、调发布脚本。
// 纯文件/进程操作，不 include imgui，可脱离窗口单测。
class SdkService {
public:
    // 读取 <sdkRepo>/registry.json（不存在/损坏返回空表）。
    [[nodiscard]] static std::vector<SdkVersionInfo> LoadRegistry(const std::string& sdkRepo);

    // 读取 <sdkDir>/sdk.json。
    [[nodiscard]] static bool LoadSnapshotInfo(const std::string& sdkDir, SdkVersionInfo& out,
                                               std::string* error = nullptr);

    // 读取 <sdkDir>/sdk.json 的 files 表（相对路径 → SHA256，统一小写），供差异报告/完整性比对。
    // 文件缺失/解析失败/无 files 表返回 false 并给出原因。
    [[nodiscard]] static bool LoadSnapshotFiles(const std::string& sdkDir,
                                                std::map<std::string, std::string>& files,
                                                std::string* error = nullptr);

    // 解析项目 SDK 引用：gs-sdk://<ver> → <sdkRepo>/<ver>；local://engine-sdk → <projectDir>/engine-sdk。
    [[nodiscard]] static SdkRef ResolveRef(const std::string& projectDir, const std::string& sdkRef,
                                           const std::string& sdkRepo);

    // 按 sdk.json 的 files 表逐文件复算 SHA256；最多把 10 条不符样本写入 mismatchSamples。
    [[nodiscard]] static SdkVerifyResult VerifySnapshot(
        const std::string& sdkDir, std::vector<std::string>* mismatchSamples = nullptr);

    // 删除 registry 中某个版本（二次确认由 UI 负责；这里只做安全校验：目录必须是 sdkRepo 直接子目录）。
    [[nodiscard]] static bool DeleteVersion(const std::string& sdkRepo, const std::string& version,
                                            std::string& error);

    // 「锁定到项目」：复制快照到 <projectDir>/engine-sdk（文件只读），改写 project.json sdk 字段为
    // local://engine-sdk，并把 vcxproj 的 GSSDK_DIR 一行改为 $(ProjectDir)engine-sdk\。
    [[nodiscard]] static bool EmbedProject(const std::string& projectDir,
                                           const ManagerSettings& settings, std::string& output);

    // 调 tools/export_sdk.ps1 发布新版本，逐行回调输出（供界面流式显示）。
    [[nodiscard]] static bool Publish(const ManagerSettings& settings, bool allowDirty, bool skipBuild,
                                      const std::function<void(const std::string&)>& onLine,
                                      int* exitCode = nullptr);

    // 同步执行 PowerShell 脚本（调用 create_project.ps1 等），收集全部输出。
    [[nodiscard]] static bool RunScript(const std::string& scriptPath,
                                        const std::vector<std::string>& args,
                                        const std::function<void(const std::string&)>& onLine,
                                        int* exitCode = nullptr);

    // 直接执行一条命令行（不经过 PowerShell，经 CreateProcessW + 管道逐行回调输出）；
    // 返回是否成功启动进程，exitCode 出参。供迁移编译验证（python vcxproj_build.py / git）使用。
    [[nodiscard]] static bool RunCommand(const std::string& commandLine,
                                         const std::string& workingDir,
                                         const std::function<void(const std::string&)>& onLine,
                                         int* exitCode = nullptr);
};

} // namespace gs::manager
