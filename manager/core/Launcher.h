#pragma once

#include <string>

#include "manager/core/ProjectService.h"
#include "manager/core/SettingsStore.h"

namespace gs::manager {

struct LaunchResult {
    bool ok = false;
    unsigned long pid = 0;
    std::string message;
};

// 编辑器 exe 的来源（方案书 §3 解析链）：
//   Snapshot       共享快照 <sdkPath>/bin/x64/<Cfg>/GSEngineEditor.exe（主路径）
//   Embedded       embed 快照 <项目>/engine-sdk/bin/x64/<Cfg>/GSEngineEditor.exe（主路径）
//   FallbackGlobal 快照不含编辑器 / SDK 解析失败 → settings.editorExe 兜底（带 warning）
enum class EditorExeSource { Snapshot, Embedded, FallbackGlobal };

// ResolveEditorExe 的纯解析结果（不启动进程，供界面展示与单测断言）。
struct EditorExeResolution {
    std::string exePath;      // 解析出的 exe；FallbackGlobal 且 editorExe 未配置时为空
    EditorExeSource source = EditorExeSource::FallbackGlobal;
    std::string warning;      // 回退原因/风险提示；走快照主路径时为空
    std::string config;       // 实际命中的配置（Debug/Release）；FallbackGlobal 时为空
    std::string sdkDir;       // 命中的快照目录；FallbackGlobal 时为空
};

// 版本检测结论（纯函数 EvaluateEditorVersion 的输出，供界面着色与单测断言）。
struct EditorVersionCheck {
    bool mismatch = false;   // true = 橙色提示（不一致 / dev 无法确认 / 查询失败）
    std::string message;
};

// 进程启动器：组装命令行与环境变量，拉起游戏 exe / 编辑器进程。
// 协议见方案书 §6.4（M4 起编辑器用 --project 自带资源根与状态目录，不再注入 GS_ASSETS）：
//   游戏   cwd=<项目根>，<项目>/build/<Config>/<项目名>.exe（项目根下 AssetPaths 自动命中 assets/）
//   编辑器 cwd=<项目根>，GSEngineEditor.exe --project=<项目根> --open=<startupScene> --api=<editorApi>
//          编辑器 exe 取自项目自己的 SDK 快照（版本绑定方案：快照 bin/x64/<Cfg>/ 内，与头/库同一提交）；
//          快照不含编辑器（历史快照 / -SkipEditor 发布）或 SDK 解析失败时回退 settings.editorExe，
//          并给出 warning 由界面二次确认；快照来源时把 <快照>/bin/x64 注入子进程 PATH 兜底 DLL 搜索。
class Launcher {
public:
    // 纯函数：拼编辑器命令行（供界面显示/单测断言，不启动进程）。
    [[nodiscard]] static std::string BuildEditorCommandLine(const std::string& editorExe,
                                                            const std::string& projectDir,
                                                            const std::string& startupScene,
                                                            const std::string& editorApi = "opengl");

    // 纯函数：按「embed 快照 → 共享快照 → 全局兜底」解析编辑器 exe，不启动进程。
    // ① project.embedded 且 sdkOk → <sdkPath>/bin/x64/<Cfg>/GSEngineEditor.exe（Embedded）
    // ② project.sdkOk → <sdkPath>/bin/x64/<Cfg>/GSEngineEditor.exe（Snapshot，主路径）
    // ③ 其余 → settings.editorExe（FallbackGlobal，warning 写明原因与风险）
    // 存在性只看文件（不解析 sdk.json：快照不可变，文件在不在即最朴素判定）；
    // config 缺失时按 另一配置 回退一次（与 LaunchGame 的 Debug↔Release 回退同口径）。
    [[nodiscard]] static EditorExeResolution ResolveEditorExe(const ProjectInfo& project,
                                                              const ManagerSettings& settings,
                                                              const std::string& config = "Debug");

    // 来源标签： "[快照 8ab86e5]" / "[embed 8ab86e5]" / "[全局兜底]"，用于 message 与日志。
    [[nodiscard]] static std::string DescribeEditorSource(const ProjectInfo& project,
                                                          const EditorExeResolution& resolved);

    // 启动游戏可执行文件；Debug 缺失时回退 Release；GS_ASSETS 从子进程环境中剔除。
    [[nodiscard]] static LaunchResult LaunchGame(const ProjectInfo& project,
                                                 const std::string& config = "Debug");

    // 启动编辑器（M4：--project=<项目根>，资源根与状态目录由编辑器按项目模式解析）。
    // 内部先 ResolveEditorExe 再启动；回退确认由界面层（ManagerLayer）在调用前拦截。
    [[nodiscard]] static LaunchResult LaunchEditor(const ProjectInfo& project,
                                                   const ManagerSettings& settings);

    // 用已解析结果启动（界面二次确认弹层里展示的命令行与实际执行完全一致）。
    [[nodiscard]] static LaunchResult LaunchEditorResolved(const ProjectInfo& project,
                                                           const ManagerSettings& settings,
                                                           const EditorExeResolution& resolved);

    // 诊断（P3）：运行 `<exe> --version` 并解析 "GSEngineEditor <version>"；失败返回 false 并给出原因。
    [[nodiscard]] static bool QueryEditorVersion(const std::string& exePath, std::string& version,
                                                 std::string& error);

    // 纯函数：把 --version 结果与预期 SDK 版本比对，生成提示文案（不启动进程）。
    //   version 为空        → 查询失败（errorReason 为原因），mismatch=true
    //   expected 为空       → 无预期 SDK 版本可比较，mismatch=false
    //   version == expected → 一致，mismatch=false
    //   version == "dev"    → 未注入 commit 的本地构建，无法确认对应 SDK（不是"不一致"），mismatch=true
    //   其余                → 不一致，mismatch=true；isFallback 决定尾部说明是兜底风险还是快照被替换
    [[nodiscard]] static EditorVersionCheck EvaluateEditorVersion(const std::string& version,
                                                                  const std::string& errorReason,
                                                                  const std::string& exePath,
                                                                  const std::string& editorLabel,
                                                                  const std::string& expectedVersion,
                                                                  const std::string& expectedLabel,
                                                                  bool isFallback);

    // 资源管理器打开项目目录。
    [[nodiscard]] static bool OpenFolder(const std::string& dir, std::string& error);
};

} // namespace gs::manager
