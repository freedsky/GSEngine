#include "editor/core/EditorSettings.h"

#include <string>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

// nlohmann 解析/读取都走不抛异常的写法：工程禁用异常（异常路径会 abort）。
bool ReadBool(const nlohmann::json& json, const char* key, bool fallback) {
    if (!json.is_object()) {
        return fallback;
    }
    const auto it = json.find(key);
    if (it == json.end() || !it->is_boolean()) {
        return fallback;
    }
    return it->get<bool>();
}

float ReadFloat(const nlohmann::json& json, const char* key, float fallback) {
    if (!json.is_object()) {
        return fallback;
    }
    const auto it = json.find(key);
    if (it == json.end() || !it->is_number()) {
        return fallback;
    }
    return it->get<float>();
}

} // namespace

EditorSettings EditorSettings::Load(const std::string& path) {
    EditorSettings settings;

    // 首次运行（或删掉设置文件后）没有文件是正常情况：先 Exists 再读，
    // 避免 FileSystem::ReadText 对"文件不存在"打一条 ERROR 误导用户（M4.5）。
    if (!gs::FileSystem::Exists(path)) {
        return settings;
    }
    const auto text = gs::FileSystem::ReadText(path);
    if (!text) {
        return settings;
    }

    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
        GS_LOG_WARN("编辑器设置文件解析失败，使用默认设置: {}", path);
        return settings;
    }

    if (const auto it = root.find("lastScene"); it != root.end() && it->is_string()) {
        settings.lastScene = it->get<std::string>();
    }

    if (const auto it = root.find("camera"); it != root.end() && it->is_object()) {
        const nlohmann::json& camera = *it;
        settings.cameraX = ReadFloat(camera, "x", 0.0f);
        settings.cameraY = ReadFloat(camera, "y", 0.0f);
        settings.cameraZoom = ReadFloat(camera, "zoom", 1.0f);
        if (settings.cameraZoom < 0.01f || settings.cameraZoom > 64.0f) {
            settings.cameraZoom = 1.0f;
        }
        settings.hasCamera = true;
    }

    if (const auto it = root.find("openPanels"); it != root.end() && it->is_object()) {
        const nlohmann::json& panels = *it;
        settings.showHierarchy = ReadBool(panels, "hierarchy", true);
        settings.showInspector = ReadBool(panels, "inspector", true);
        settings.showSceneView = ReadBool(panels, "sceneView", true);
        settings.showProject = ReadBool(panels, "project", true);
        settings.showConsole = ReadBool(panels, "console", true);
    }
    return settings;
}

bool EditorSettings::Save(const std::string& path) const {
    nlohmann::json root = nlohmann::json::object();
    root["lastScene"] = lastScene;

    nlohmann::json camera = nlohmann::json::object();
    camera["x"] = cameraX;
    camera["y"] = cameraY;
    camera["zoom"] = cameraZoom;
    root["camera"] = std::move(camera);

    nlohmann::json panels = nlohmann::json::object();
    panels["hierarchy"] = showHierarchy;
    panels["inspector"] = showInspector;
    panels["sceneView"] = showSceneView;
    panels["project"] = showProject;
    panels["console"] = showConsole;
    root["openPanels"] = std::move(panels);

    const std::string text = root.dump(2);
    if (!gs::FileSystem::WriteText(path, text)) {
        GS_LOG_WARN("编辑器设置写入失败: {}", path);
        return false;
    }
    return true;
}

} // namespace gs::editor
