#include "manager/core/ProjectService.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <set>
#include <string_view>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "manager/core/PathUtil.h"
#include "manager/core/SdkService.h"
#include "platform/FileSystem.h"

namespace gs::manager {
namespace {

std::string ReadJsonString(const nlohmann::json& object, const char* key) {
    if (!object.is_object()) {
        return {};
    }
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

std::string BaseName(const std::string& path) {
    const std::string normalized = NormalizePath(path);
    const std::size_t slash = normalized.find_last_of('/');
    return slash == std::string::npos ? normalized : normalized.substr(slash + 1);
}

std::string UpperAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

std::string LowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// ancestor 是否为 path 本身或其上级目录（两者均为规范化 '/' 路径；Windows 路径大小写不敏感，
// 统一按小写 ASCII 比较，中文等非 ASCII 字节原样比较）。
bool IsAncestorOrSame(const std::string& ancestor, const std::string& path) {
    if (ancestor.empty() || path.empty()) {
        return false;
    }
    const std::string na = LowerAscii(ancestor);
    const std::string np = LowerAscii(path);
    if (na == np) {
        return true;
    }
    if (na.back() == '/') {
        return np.rfind(na, 0) == 0;
    }
    return np.size() > na.size() && np.compare(0, na.size(), na) == 0 && np[na.size()] == '/';
}

bool IsDiskRoot(const std::string& normalized) {
    return normalized == "/" ||
           (normalized.size() == 3 && normalized[1] == ':' && normalized[2] == '/');
}

} // namespace

bool ProjectService::ValidateName(const std::string& name, std::string& error) {
    if (name.empty() ||
        std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isspace(c) != 0; })) {
        error = "项目名不能为空";
        return false;
    }
    for (const char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' ||
            c == '|' || c == '?' || c == '*') {
            error = "项目名含非法字符（不能含 < > : \" / \\ | ? * 或控制字符）: " + name;
            return false;
        }
    }
    if (name.back() == '.' || name.back() == ' ') {
        error = "项目名不能以点或空格结尾: " + name;
        return false;
    }
    const std::string upper = UpperAscii(name);
    if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL" ||
        (upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) &&
         upper[3] >= '1' && upper[3] <= '9')) {
        error = "项目名是系统保留名: " + name;
        return false;
    }
    return true;
}

std::vector<TemplateInfo> ProjectService::ListTemplates(const ManagerSettings& settings) {
    std::vector<TemplateInfo> templates;
    const std::string root = JoinPath(settings.engineDir, "template");
    if (!IsDirectory(root)) {
        return templates;
    }
    for (const std::string& sub : ListSubdirectories(root)) {
        const std::string metaPath = JoinPath(JoinPath(root, sub), "template.json");
        if (!IsRegularFile(metaPath)) {
            continue;
        }
        const auto text = gs::FileSystem::ReadText(metaPath);
        if (!text) {
            continue;
        }
        const nlohmann::json meta = nlohmann::json::parse(*text, nullptr, false);
        if (meta.is_discarded() || !meta.is_object()) {
            GS_LOG_WARN("项目服务: 模板元信息解析失败: {}", metaPath);
            continue;
        }
        TemplateInfo info;
        info.id = ReadJsonString(meta, "id");
        if (info.id.empty()) {
            continue;
        }
        info.name = ReadJsonString(meta, "name");
        if (info.name.empty()) {
            info.name = info.id;
        }
        info.description = ReadJsonString(meta, "description");
        const auto versionIt = meta.find("version");
        if (versionIt != meta.end() && versionIt->is_number_integer()) {
            info.version = versionIt->get<int>();
        }
        templates.push_back(std::move(info));
    }
    std::sort(templates.begin(), templates.end(), [](const TemplateInfo& a, const TemplateInfo& b) {
        const bool aBase = a.id == "game-template";
        const bool bBase = b.id == "game-template";
        if (aBase != bBase) {
            return aBase;
        }
        return a.id < b.id;
    });
    return templates;
}

ProjectInfo ProjectService::Load(const std::string& projectDir, const ManagerSettings& settings) {
    ProjectInfo info;
    info.dir = AbsolutePath(projectDir);
    if (info.dir.empty()) {
        info.dir = NormalizePath(projectDir);
    }
    info.name = BaseName(info.dir);
    const std::string projectJsonPath = JoinPath(info.dir, "project.json");
    if (!IsDirectory(info.dir)) {
        info.error = "目录不存在: " + info.dir;
        return info;
    }
    if (!IsRegularFile(projectJsonPath)) {
        info.error = "缺少 project.json: " + projectJsonPath;
        return info;
    }
    const auto text = gs::FileSystem::ReadText(projectJsonPath);
    if (!text) {
        info.error = "无法读取 project.json";
        return info;
    }
    const nlohmann::json root = nlohmann::json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        info.error = "project.json 解析失败（JSON 非法）";
        return info;
    }
    const std::string name = ReadJsonString(root, "name");
    if (!name.empty()) {
        info.name = name;
    }
    info.sdkRef = ReadJsonString(root, "sdk");
    info.startupScene = ReadJsonString(root, "startupScene");
    if (info.startupScene.empty()) {
        info.startupScene = "scenes/main.scene";
    }
    info.valid = true;

    const SdkRef resolved = SdkService::ResolveRef(info.dir, info.sdkRef, settings.sdkRepo);
    info.sdkOk = resolved.ok;
    info.embedded = resolved.embedded;
    info.sdkVersion = resolved.version;
    info.sdkPath = resolved.dir;
    info.sdkError = resolved.error;
    return info;
}

std::vector<ProjectInfo> ProjectService::Scan(const ManagerSettings& settings,
                                             const std::vector<RecentProject>& recent) {
    std::vector<ProjectInfo> result;
    std::set<std::string> seen;

    // 最近列表优先（保持顺序）
    for (const RecentProject& entry : recent) {
        const std::string normalized = NormalizePath(entry.path);
        if (normalized.empty() || seen.count(normalized) != 0) {
            continue;
        }
        seen.insert(normalized);
        result.push_back(Load(normalized, settings));
    }

    // projectsDir 下的其它项目（按目录名排序）
    const std::string projectsDir = NormalizePath(settings.projectsDir);
    for (const std::string& sub : ListSubdirectories(projectsDir)) {
        const std::string dir = JoinPath(projectsDir, sub);
        if (!IsRegularFile(JoinPath(dir, "project.json"))) {
            continue;
        }
        const std::string normalized = NormalizePath(dir);
        if (seen.count(normalized) != 0) {
            continue;
        }
        seen.insert(normalized);
        result.push_back(Load(normalized, settings));
    }
    return result;
}

std::vector<std::string> ProjectService::FindReferencing(const ManagerSettings& settings,
                                                         const std::vector<RecentProject>& recent,
                                                         const std::string& version) {
    std::vector<std::string> hits;
    for (const ProjectInfo& info : Scan(settings, recent)) {
        if (!info.valid || info.embedded) {
            continue;
        }
        if (info.sdkRef == ("gs-sdk://" + version)) {
            hits.push_back(info.dir);
        }
    }
    return hits;
}

bool ProjectService::Create(const ManagerSettings& settings, const std::string& name,
                            const std::string& location, const std::string& sdkVersion,
                            bool embed, bool gitInit, const std::string& templateId,
                            const std::function<void(const std::string&)>& onLine,
                            std::string* createdDir) {
    std::string nameError;
    if (!ValidateName(name, nameError)) {
        if (onLine) {
            onLine("创建失败: " + nameError);
        }
        GS_LOG_WARN("项目服务: 创建被拒绝: {}", nameError);
        return false;
    }
    const std::string normalizedLocation = AbsolutePath(location);
    if (normalizedLocation.empty()) {
        if (onLine) {
            onLine("创建失败: 项目位置不能为空");
        }
        return false;
    }
    if (PathExists(JoinPath(normalizedLocation, name))) {
        const std::string message = "创建失败: 目标目录已存在: " +
                                    JoinPath(normalizedLocation, name);
        if (onLine) {
            onLine(message);
        }
        GS_LOG_WARN("项目服务: {}", message);
        return false;
    }
    const std::string script = JoinPath(settings.engineDir, "tools/create_project.ps1");
    const std::string effectiveTemplate = templateId.empty() ? "game-template" : templateId;
    std::vector<std::string> args = {"-Name", name, "-Location", normalizedLocation,
                                     "-EngineDir", settings.engineDir,
                                     "-SdkRepo", settings.sdkRepo,
                                     "-Template", effectiveTemplate};
    if (!sdkVersion.empty()) {
        args.push_back("-SdkVersion");
        args.push_back(sdkVersion);
    }
    if (embed) {
        args.push_back("-Embed");
    }
    if (gitInit) {
        args.push_back("-GitInit");
    }
    int exitCode = -1;
    std::string captured;
    const bool started = SdkService::RunScript(
        script, args,
        [&](const std::string& line) {
            captured += line;
            captured.push_back('\n');
            if (onLine) {
                onLine(line);
            }
        },
        &exitCode);
    const bool ok = started && exitCode == 0;
    if (ok) {
        const std::string dir = JoinPath(normalizedLocation, name);
        GS_LOG_INFO("项目服务: 项目已创建: {}（sdk={} embed={} gitInit={} template={}）", dir,
                    sdkVersion, embed, gitInit, effectiveTemplate);
        if (createdDir != nullptr) {
            *createdDir = dir;
        }
    } else {
        GS_LOG_ERROR("项目服务: 创建项目失败（exitCode={}）: {}", exitCode, name);
    }
    return ok;
}

bool ProjectService::Delete(const ManagerSettings& settings, const std::string& projectDir,
                            std::string& error) {
    const std::string target = NormalizePath(AbsolutePath(projectDir));
    if (target.empty()) {
        error = "项目路径为空";
        return false;
    }
    if (IsDiskRoot(target)) {
        error = "拒绝删除磁盘根目录: " + target;
        return false;
    }
    const std::string engineDir = NormalizePath(AbsolutePath(settings.engineDir));
    const std::string sdkRepo = NormalizePath(AbsolutePath(settings.sdkRepo));
    const std::string projectsDir = NormalizePath(AbsolutePath(settings.projectsDir));

    // 1) 目标不能是受保护目录本身，也不能是它们的上级目录（例如 D:/games 的父目录 D:/）。
    struct ProtectedPath {
        const char* label;
        const std::string* path;
    };
    const ProtectedPath protectedPaths[] = {
        {"引擎目录", &engineDir},
        {"SDK 仓库", &sdkRepo},
        {"默认项目位置", &projectsDir},
    };
    for (const ProtectedPath& item : protectedPaths) {
        if (!item.path->empty() && IsAncestorOrSame(target, *item.path)) {
            error = std::string("拒绝删除受保护目录（") + item.label + "）或其上级目录: " + target;
            return false;
        }
    }
    // 2) 只删真实存在的项目目录，且必须带 project.json（不碰任意目录，也不碰无清单引擎源码树）。
    if (!IsDirectory(target)) {
        error = "项目目录不存在: " + target;
        return false;
    }
    if (!IsRegularFile(JoinPath(target, "project.json"))) {
        error = "目录缺少 project.json，拒绝删除: " + target;
        return false;
    }
    // embed 项目的 engine-sdk 快照是只读文件：先清只读属性再递归删除。
    ClearReadOnlyRecursive(target);
    if (!RemoveAll(target)) {
        error = "删除项目目录失败（文件可能被占用，请先关闭使用该项目的编辑器/进程）: " + target;
        GS_LOG_WARN("项目服务: 删除项目目录失败: {}", target);
        return false;
    }
    GS_LOG_INFO("项目服务: 已删除项目目录: {}", target);
    return true;
}

std::string ProjectService::NowIso8601() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char buffer[64] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S%z", &local);
    std::string text = buffer;
    // %z 形如 +0800 → 规范成 +08:00
    if (text.size() >= 5) {
        const std::size_t n = text.size();
        text.insert(n - 2, ":");
    }
    return text;
}

} // namespace gs::manager
