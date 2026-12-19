#include "editor/core/SceneFileService.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "editor/core/SceneTextureBinder.h"
#include "foundation/ResourceManager.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

bool IsAbsolutePath(const std::string& path) {
    if (path.empty()) {
        return false;
    }
    // POSIX 风格根路径与 Windows 盘符（C:/... 或 C:\...）都按绝对路径原样使用。
    if (path[0] == '/' || path[0] == '\\') {
        return true;
    }
    return path.size() >= 2 && path[1] == ':';
}

bool EndsWithNoCase(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) {
        return false;
    }
    const std::string_view tail = text.substr(text.size() - suffix.size());
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        const auto lhs = static_cast<unsigned char>(tail[i]);
        const auto rhs = static_cast<unsigned char>(suffix[i]);
        if (std::tolower(lhs) != std::tolower(rhs)) {
            return false;
        }
    }
    return true;
}

// 取文件名（去目录、去扩展名）作为 Scene::Name()，仅用于显示。
std::string SceneDisplayName(const std::string& path) {
    std::string name = path;
    const std::string::size_type slash = name.find_last_of("/\\");
    if (slash != std::string::npos) {
        name.erase(0, slash + 1);
    }
    const std::string::size_type dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        name.erase(dot);
    }
    return name.empty() ? std::string{"scene"} : name;
}

} // namespace

SceneFileService::SceneFileService() : m_Scene(std::make_unique<gs::Scene>("未命名")) {}

SceneFileService::~SceneFileService() = default;

gs::Scene& SceneFileService::Scene() noexcept {
    return *m_Scene;
}

const gs::Scene& SceneFileService::Scene() const noexcept {
    return *m_Scene;
}

// ---- 路径工具 ---------------------------------------------------------------

std::string SceneFileService::NormalizeScenePath(const std::string& rawInput) {
    // 1) 去首尾空白、反斜杠改 `/`
    std::string path;
    path.reserve(rawInput.size() + 8);
    for (const char ch : rawInput) {
        if (ch == '\\') {
            path.push_back('/');
        } else {
            path.push_back(ch);
        }
    }
    const auto notSpace = [](unsigned char c) { return std::isspace(c) == 0; };
    path.erase(path.begin(), std::find_if(path.begin(), path.end(), notSpace));
    path.erase(std::find_if(path.rbegin(), path.rend(), notSpace).base(), path.end());
    if (path.empty()) {
        return {};
    }

    // 2) 纯文件名放进 scenes/；含 `/` 的相对路径与绝对路径保持原样
    if (!IsAbsolutePath(path) && path.find('/') == std::string::npos) {
        path = "scenes/" + path;
    }

    // 3) 自动补 .scene 后缀
    if (!EndsWithNoCase(path, ".scene")) {
        path += ".scene";
    }
    return path;
}

std::string SceneFileService::ResolveScenePath(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    if (IsAbsolutePath(path)) {
        return path;
    }
    return gs::AssetPaths::PathOf(path);
}

// ---- 操作 -------------------------------------------------------------------

bool SceneFileService::New() {
    m_Scene->Clear();
    m_Scene->SetName("未命名");
    m_Path.clear();
    ++m_LoadSerial;
    GS_LOG_INFO("编辑器: 已新建空场景");
    return true;
}

bool SceneFileService::Open(const std::string& path, gs::ResourceManager* resources) {
    const std::string fullPath = ResolveScenePath(path);
    if (fullPath.empty()) {
        GS_LOG_ERROR("编辑器: 无法解析场景路径 '{}'（assets 根目录不可用，可设置 GS_ASSETS）",
                     path);
        return false;
    }

    // Load 的既有保证：失败（读不到 / JSON 语法错 / version 不认识）时 out 原样不动，
    // 所以这里失败直接返回即可，不需要自己备份旧场景。
    if (!gs::SceneSerializer::Load(*m_Scene, fullPath)) {
        GS_LOG_ERROR("编辑器: 打开场景失败，当前场景保持不变: {}", path);
        return false;
    }

    m_Path = path;
    ++m_LoadSerial;
    m_Scene->SetName(SceneDisplayName(path));

    // 加载器只填 texturePath、不解析运行时纹理指针：统一在这里回填。
    if (resources != nullptr) {
        SceneTextureBinder::Bind(*m_Scene, *resources);
    }
    m_Scene->RefreshTransforms();
    GS_LOG_INFO("编辑器: 已打开场景 '{}'（{} 个实体）", m_Path, m_Scene->EntityCount());
    return true;
}

bool SceneFileService::Reload(gs::ResourceManager* resources) {
    if (m_Path.empty()) {
        GS_LOG_WARN("编辑器: 当前场景没有文件路径，无法重新加载");
        return false;
    }
    const std::string path = m_Path;
    return Open(path, resources);
}

bool SceneFileService::OpenInitial(const std::string& preferred,
                                   gs::ResourceManager* resources) {
    if (!preferred.empty()) {
        if (Open(preferred, resources)) {
            return true;
        }
        GS_LOG_WARN("编辑器: 启动参数指定的场景 '{}' 打开失败，回退到默认场景", preferred);
    }

    if (const auto root = gs::AssetPaths::AssetsRoot()) {
        const std::string scenesDir = *root + "/scenes";
        if (const auto entries = gs::FileSystem::ListDirectory(scenesDir)) {
            std::vector<std::string> names;
            for (const gs::FileSystem::DirEntry& entry : *entries) {
                if (!entry.isDirectory && EndsWithNoCase(entry.name, ".scene")) {
                    names.push_back(entry.name);
                }
            }
            std::sort(names.begin(), names.end());
            for (const std::string& name : names) {
                if (Open("scenes/" + name, resources)) {
                    return true;
                }
            }
            if (!names.empty()) {
                GS_LOG_WARN("编辑器: assets/scenes 下的场景均无法加载，改用空场景");
            }
        }
    }

    New();
    return false;
}

bool SceneFileService::Save() {
    if (m_Path.empty()) {
        GS_LOG_ERROR("编辑器: 当前场景没有文件路径，无法保存（请使用另存为）");
        return false;
    }
    const std::string fullPath = ResolveScenePath(m_Path);
    if (fullPath.empty()) {
        GS_LOG_ERROR("编辑器: 无法解析保存路径 '{}'（assets 根目录不可用）", m_Path);
        return false;
    }

    // 已删除但还在延迟队列里的实体不能写进存档（读回来会"复活"）。
    m_Scene->FlushPendingDestroy();
    if (!gs::SceneSerializer::Save(*m_Scene, fullPath)) {
        GS_LOG_ERROR("编辑器: 保存场景失败: {}", fullPath);
        return false;
    }
    GS_LOG_INFO("编辑器: 已保存场景 '{}'（{} 个实体）", m_Path, m_Scene->EntityCount());
    return true;
}

bool SceneFileService::SaveAs(const std::string& rawInput) {
    const std::string normalized = NormalizeScenePath(rawInput);
    if (normalized.empty()) {
        GS_LOG_ERROR("编辑器: 另存为失败——路径为空");
        return false;
    }
    const std::string fullPath = ResolveScenePath(normalized);
    if (fullPath.empty()) {
        GS_LOG_ERROR("编辑器: 另存为失败——无法解析路径 '{}'（assets 根目录不可用）",
                     normalized);
        return false;
    }

    m_Scene->FlushPendingDestroy();
    if (!gs::SceneSerializer::Save(*m_Scene, fullPath)) {
        GS_LOG_ERROR("编辑器: 另存为失败: {}", fullPath);
        return false;
    }

    // 写盘成功后才切换路径与显示名（失败保持原状）。
    m_Path = normalized;
    m_Scene->SetName(SceneDisplayName(m_Path));
    GS_LOG_INFO("编辑器: 已另存为 '{}'（{} 个实体）", m_Path, m_Scene->EntityCount());
    return true;
}

} // namespace gs::editor
