#pragma once

#include <string>

namespace gs::editor {

// 编辑器应用状态（M4.4 持久化）：写到 exe 同目录的 editor.settings.json。
// 与 imgui.ini 分工：imgui.ini 记停靠布局/窗口几何；这里记「跟工程运行状态有关」的东西。
//
// 字段：
//   lastScene  上次打开/保存的场景路径（相对 assets/ 或绝对路径；空串 = 无）
//   camera     场景视图相机 {pos:[x,y], zoom}
//   openPanels 五个面板的可见性（视图菜单勾选状态）
//
// 读取失败/文件不存在都返回默认值，不崩、不阻断启动；写入失败只记 WARN。
struct EditorSettings {
    std::string lastScene;

    bool hasCamera = false;
    float cameraX = 0.0f;
    float cameraY = 0.0f;
    float cameraZoom = 1.0f;

    bool showHierarchy = true;
    bool showInspector = true;
    bool showSceneView = true;
    bool showProject = true;
    bool showConsole = true;

    // 从 path 读取；文件不存在 → 默认值（静默）；解析失败 → 默认值 + WARN。
    [[nodiscard]] static EditorSettings Load(const std::string& path);

    // 写回 path（UTF-8，缩进 JSON）。失败记 WARN 并返回 false。
    [[nodiscard]] bool Save(const std::string& path) const;
};

} // namespace gs::editor
