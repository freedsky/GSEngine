#pragma once

#include <string>

namespace gs::editor {

// 编辑器项目模式（M4：--project=<项目根>）的路径口径：
//   资源根   <项目>/assets（进程内设 GS_ASSETS，引擎 AssetPaths 优先级最高）
//   状态目录 <项目>/.editor（editor.settings.json 与 imgui.ini）
// 场景相对路径（如 "scenes/main.scene"）经 AssetPaths 解析后全部落在项目内，
// 打开 / 保存 / 另存为 / 最近场景互不串目录。
//
// 未启用项目模式（无 --project 或解析失败）时保持旧行为：资源按 cwd 自动探测、
// 状态写 exe 同目录（回归项）。
struct EditorProjectMode {
    bool active = false;
    std::string projectDir;   // 规范化后的项目根：'/' 分隔、无尾斜杠（盘符根保留 "X:/"）
    std::string projectName;  // project.json 的 name；缺失/解析失败时取目录名
    std::string assetsDir;    // <项目>/assets
    std::string stateDir;     // <项目>/.editor；空串 = 状态退回 exe 同目录
    std::string settingsPath; // <stateDir>/editor.settings.json
    std::string iniPath;      // <stateDir>/imgui.ini
    std::string error;        // 未启用原因（空 = 未指定或正常启用）
};

// 解析 --project=<raw>：纯路径计算（不建目录、不改环境）。
// 规则：去首尾空白、反斜杠→'/'、相对路径按当前 cwd 转绝对、规范化；目录必须存在且包含
// assets/ 子目录，否则 active=false 且在 error 里写明原因。
[[nodiscard]] EditorProjectMode ResolveProjectMode(const std::string& rawProjectPath);

// 创建 <项目>/.editor（幂等）。失败时清空 stateDir/settingsPath/iniPath（调用方回退 exe 同目录）
// 并写 WARN，返回 false。
[[nodiscard]] bool EnsureProjectStateDir(EditorProjectMode& mode);

// 进程级设置 GS_ASSETS=<项目>/assets（--project 优先于外部已设的 GS_ASSETS）。
[[nodiscard]] bool ApplyProjectModeEnvironment(const EditorProjectMode& mode);

} // namespace gs::editor
