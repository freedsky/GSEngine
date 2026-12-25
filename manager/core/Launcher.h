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

// 进程启动器：组装命令行与环境变量，拉起游戏 exe / 编辑器进程。
// 协议见方案书 §6.4（M4 起编辑器用 --project 自带资源根与状态目录，不再注入 GS_ASSETS）：
//   游戏   cwd=<项目根>，<项目>/build/<Config>/<项目名>.exe（项目根下 AssetPaths 自动命中 assets/）
//   编辑器 GSEngineEditor.exe --project=<项目根> --open=<startupScene> --api=<editorApi>
//          editorApi 取 ManagerSettings::editorApi（opengl 默认 / vulkan / auto）
class Launcher {
public:
    // 纯函数：拼编辑器命令行（供界面显示/单测断言，不启动进程）。
    [[nodiscard]] static std::string BuildEditorCommandLine(const std::string& editorExe,
                                                            const std::string& projectDir,
                                                            const std::string& startupScene,
                                                            const std::string& editorApi = "opengl");

    // 启动游戏可执行文件；Debug 缺失时回退 Release；GS_ASSETS 从子进程环境中剔除。
    [[nodiscard]] static LaunchResult LaunchGame(const ProjectInfo& project,
                                                 const std::string& config = "Debug");

    // 启动编辑器（M4：--project=<项目根>，资源根与状态目录由编辑器按项目模式解析）。
    [[nodiscard]] static LaunchResult LaunchEditor(const ProjectInfo& project,
                                                   const ManagerSettings& settings);

    // 资源管理器打开项目目录。
    [[nodiscard]] static bool OpenFolder(const std::string& dir, std::string& error);
};

} // namespace gs::manager
