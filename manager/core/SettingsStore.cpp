#include "manager/core/SettingsStore.h"

#include <algorithm>
#include <ctime>
#include <string_view>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "manager/core/PathUtil.h"
#include "platform/FileSystem.h"

namespace gs::manager {
namespace {

std::string ReadString(const nlohmann::json& object, const char* key, const std::string& fallback) {
    if (!object.is_object()) {
        return fallback;
    }
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        return fallback;
    }
    const std::string value = it->get<std::string>();
    return value.empty() ? fallback : value;
}

} // namespace

ManagerSettings ManagerSettings::Defaults() {
    ManagerSettings settings;
    settings.engineDir = "D:/GSEngine";
    settings.sdkRepo = settings.engineDir + "/gs-sdk";
    settings.projectsDir = "D:/games";
    settings.editorExe = settings.engineDir + "/x64/Debug/GSEngineEditor.exe";
    return settings;
}

void ManagerSettings::Normalize() {
    const ManagerSettings& defaults = Defaults();
    engineDir = NormalizePath(engineDir.empty() ? defaults.engineDir : engineDir);
    projectsDir = NormalizePath(projectsDir.empty() ? defaults.projectsDir : projectsDir);
    sdkRepo = NormalizePath(sdkRepo.empty() ? (engineDir + "/gs-sdk") : sdkRepo);
    editorExe = NormalizePath(editorExe.empty() ? (engineDir + "/x64/Debug/GSEngineEditor.exe")
                                                : editorExe);
}

ManagerSettings ManagerSettings::Load(const std::string& path) {
    ManagerSettings settings = Defaults();
    if (!PathExists(path)) {
        return settings;
    }
    const auto text = gs::FileSystem::ReadText(path);
    if (!text) {
        settings.Normalize();
        return settings;
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
        GS_LOG_WARN("管理器设置文件解析失败，使用默认设置: {}", path);
        settings.Normalize();
        return settings;
    }
    const ManagerSettings defaults = Defaults();
    settings.engineDir = ReadString(root, "engineDir", defaults.engineDir);
    // sdkRepo 未配置时跟随 engineDir（而非硬绑默认引擎目录）
    settings.sdkRepo = ReadString(root, "sdkRepo", "");
    settings.projectsDir = ReadString(root, "projectsDir", defaults.projectsDir);
    settings.editorExe = ReadString(root, "editorExe", "");
    settings.Normalize();
    return settings;
}

bool ManagerSettings::Save(const std::string& path) const {
    nlohmann::json root = nlohmann::json::object();
    root["schema"] = 1;
    root["engineDir"] = engineDir;
    root["sdkRepo"] = sdkRepo;
    root["projectsDir"] = projectsDir;
    root["editorExe"] = editorExe;
    const std::string text = root.dump(2);
    if (!gs::FileSystem::WriteText(path, text)) {
        GS_LOG_WARN("管理器设置写入失败: {}", path);
        return false;
    }
    return true;
}

std::vector<RecentProject> RecentStore::Load(const std::string& path) {
    std::vector<RecentProject> result;
    if (!PathExists(path)) {
        return result;
    }
    const auto text = gs::FileSystem::ReadText(path);
    if (!text) {
        return result;
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
        GS_LOG_WARN("最近项目记录解析失败，已忽略: {}", path);
        return result;
    }
    const auto it = root.find("projects");
    if (it == root.end() || !it->is_array()) {
        return result;
    }
    for (const nlohmann::json& item : *it) {
        if (!item.is_object()) {
            continue;
        }
        RecentProject entry;
        entry.path = NormalizePath(ReadString(item, "path", ""));
        entry.name = ReadString(item, "name", "");
        entry.lastOpened = ReadString(item, "lastOpened", "");
        if (entry.path.empty()) {
            continue;
        }
        // 去重（同路径保留先出现的）
        const bool duplicate = std::any_of(result.begin(), result.end(),
                                           [&](const RecentProject& e) {
                                               return e.path == entry.path;
                                           });
        if (!duplicate) {
            result.push_back(std::move(entry));
        }
    }
    return result;
}

bool RecentStore::Save(const std::string& path, const std::vector<RecentProject>& recent) {
    nlohmann::json root = nlohmann::json::object();
    root["schema"] = 1;
    nlohmann::json projects = nlohmann::json::array();
    for (const RecentProject& entry : recent) {
        nlohmann::json item = nlohmann::json::object();
        item["path"] = entry.path;
        item["name"] = entry.name;
        item["lastOpened"] = entry.lastOpened;
        projects.push_back(std::move(item));
    }
    root["projects"] = std::move(projects);
    if (!gs::FileSystem::WriteText(path, root.dump(2))) {
        GS_LOG_WARN("最近项目记录写入失败: {}", path);
        return false;
    }
    return true;
}

} // namespace gs::manager
