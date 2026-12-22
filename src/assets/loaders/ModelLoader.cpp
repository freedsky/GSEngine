#include "assets/loaders/ModelLoader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

#include <nlohmann/json.hpp>

#include "assets/AssetPaths.h"
#include "assets/loaders/GltfModelLoader.h"
#include "assets/loaders/ObjModelLoader.h"
#include "core/Log.h"
#include "platform/FileSystem.h"

namespace gs {

const char* NormalModeName(ModelImportSettings::NormalMode mode) noexcept {
    switch (mode) {
        case ModelImportSettings::NormalMode::Calculate:
            return "calculate";
        case ModelImportSettings::NormalMode::None:
            return "none";
        case ModelImportSettings::NormalMode::Auto:
        default:
            return "auto";
    }
}

namespace model_util {

bool IsAbsolutePath(std::string_view path) noexcept {
    if (path.empty()) {
        return false;
    }
    if (path.front() == '/' || path.front() == '\\') {
        return true;
    }
    return path.size() >= 2 && path[1] == ':';
}

std::string NormalizePath(std::string_view path) {
    if (path.empty()) {
        return {};
    }
    std::string s(path);
    for (char& c : s) {
        if (c == '\\') {
            c = '/';
        }
    }

    std::string prefix;
    std::size_t i = 0;
    const bool leadingSlash = !s.empty() && s.front() == '/';
    if (s.size() >= 2 && s[1] == ':' && std::isalpha(static_cast<unsigned char>(s[0])) != 0) {
        prefix = s.substr(0, 2);
        i = 2;
    }

    std::vector<std::string> parts;
    std::string cur;
    for (; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == '/') {
            if (cur.empty() || cur == ".") {
                // 忽略
            } else if (cur == "..") {
                if (!parts.empty() && parts.back() != "..") {
                    parts.pop_back();
                } else if (prefix.empty() && !leadingSlash) {
                    parts.push_back("..");
                }
            } else {
                parts.push_back(cur);
            }
            cur.clear();
        } else {
            cur.push_back(s[i]);
        }
    }

    std::string out = prefix;
    if (!prefix.empty() && leadingSlash) {
        out += '/';
    } else if (leadingSlash) {
        out = "/";
    }
    for (const std::string& part : parts) {
        if (!out.empty() && out.back() != '/') {
            out += '/';
        }
        out += part;
    }
    return out;
}

std::string DirectoryOf(std::string_view path) {
    const std::string norm = NormalizePath(path);
    const std::size_t slash = norm.find_last_of('/');
    if (slash == std::string::npos) {
        return {};
    }
    if (slash == 0) {
        return "/";
    }
    return norm.substr(0, slash);
}

std::string ExtensionOf(std::string_view path) {
    const std::string norm = NormalizePath(path);
    const std::size_t slash = norm.find_last_of('/');
    const std::size_t dot = norm.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return {};
    }
    std::string ext = norm.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

std::string ResolveAbsolute(std::string_view path, std::string_view assetsRoot) {
    if (IsAbsolutePath(path)) {
        return NormalizePath(path);
    }
    if (assetsRoot.empty()) {
        return NormalizePath(path);
    }
    return NormalizePath(std::string(assetsRoot) + "/" + std::string(path));
}

std::string ResolveTextureReference(std::string_view modelAbsolutePath,
                                    std::string_view assetsRoot, std::string_view reference) {
    std::string ref(reference);
    const auto notSpace = [](unsigned char c) { return std::isspace(c) == 0; };
    ref.erase(ref.begin(), std::find_if(ref.begin(), ref.end(), notSpace));
    ref.erase(std::find_if(ref.rbegin(), ref.rend(), notSpace).base(), ref.end());
    if (ref.empty()) {
        return {};
    }
    if (IsAbsolutePath(ref)) {
        return NormalizePath(ref);
    }

    const std::string dir = DirectoryOf(modelAbsolutePath);
    const std::string abs = NormalizePath(dir.empty() ? ref : dir + "/" + ref);
    if (!assetsRoot.empty()) {
        std::string root = NormalizePath(assetsRoot);
        while (root.size() > 1 && root.back() == '/') {
            root.pop_back();
        }
        if (abs.size() > root.size() + 1 && abs.compare(0, root.size(), root) == 0 &&
            abs[root.size()] == '/') {
            return abs.substr(root.size() + 1);
        }
    }
    return abs;
}

} // namespace model_util

namespace {

using Registry = std::vector<std::unique_ptr<IModelLoader>>;

Registry& LoaderRegistry() {
    // 函数内 static：避免跨 TU 初始化顺序问题（与 PrimitiveMeshCache 同思路）。
    static Registry s_Registry;
    return s_Registry;
}

} // namespace

void RegisterModelLoader(std::unique_ptr<IModelLoader> loader) {
    if (!loader) {
        GS_LOG_WARN("ModelLoader: 拒绝注册空导入器");
        return;
    }
    Registry& registry = LoaderRegistry();
    const char* name = loader->Name();
    for (const auto& existing : registry) {
        if (std::string_view(existing->Name()) == name) {
            return; // 幂等：同名 loader 不重复登记
        }
    }
    GS_LOG_INFO("模型导入器已注册: {}", name);
    registry.push_back(std::move(loader));
}

void RegisterBuiltinModelLoaders() {
    if (!LoaderRegistry().empty()) {
        return;
    }
    RegisterModelLoader(CreateObjModelLoader());
    RegisterModelLoader(CreateGltfModelLoader());
}

void ClearModelLoaders() {
    LoaderRegistry().clear();
}

bool IsModelExtensionSupported(std::string_view path) noexcept {
    const std::string ext = model_util::ExtensionOf(path);
    return ext == ".obj" || ext == ".gltf" || ext == ".glb";
}

ModelImportSettings LoadModelImportSettings(std::string_view absoluteModelPath) {
    ModelImportSettings settings;
    const std::string sidecar = std::string(absoluteModelPath) + ".import.json";
    if (!FileSystem::Exists(sidecar)) {
        return settings;
    }
    const auto text = FileSystem::ReadText(sidecar);
    if (!text) {
        GS_LOG_WARN("模型导入设置: 读取失败 {}（使用默认设置）", sidecar);
        return settings;
    }
    const nlohmann::json json = nlohmann::json::parse(*text, nullptr, false);
    if (json.is_discarded() || !json.is_object()) {
        GS_LOG_WARN("模型导入设置: JSON 解析失败 {}（使用默认设置）", sidecar);
        return settings;
    }

    if (const auto it = json.find("scale"); it != json.end()) {
        if (it->is_number()) {
            const float scale = it->get<float>();
            if (std::isfinite(scale) && scale > 0.0f) {
                settings.scale = scale;
            } else {
                GS_LOG_WARN("模型导入设置: scale={} 非法（需 > 0），保留默认 {}", scale,
                            settings.scale);
            }
        } else {
            GS_LOG_WARN("模型导入设置: scale 不是数字，保留默认 {}", settings.scale);
        }
    }
    if (const auto it = json.find("normals"); it != json.end()) {
        if (it->is_string()) {
            const std::string value = it->get<std::string>();
            if (value == "auto") {
                settings.normals = ModelImportSettings::NormalMode::Auto;
            } else if (value == "calculate") {
                settings.normals = ModelImportSettings::NormalMode::Calculate;
            } else if (value == "none") {
                settings.normals = ModelImportSettings::NormalMode::None;
            } else {
                GS_LOG_WARN("模型导入设置: normals='{}' 未识别（auto|calculate|none），保留默认 {}",
                            value, NormalModeName(settings.normals));
            }
        } else {
            GS_LOG_WARN("模型导入设置: normals 不是字符串，保留默认 {}",
                        NormalModeName(settings.normals));
        }
    }
    if (const auto it = json.find("flipV"); it != json.end()) {
        if (it->is_boolean()) {
            settings.flipV = it->get<bool>();
        } else {
            GS_LOG_WARN("模型导入设置: flipV 不是布尔值，保留默认 false");
        }
    }
    GS_LOG_INFO("模型导入设置: {} | scale={:g} normals={} flipV={}", sidecar, settings.scale,
                NormalModeName(settings.normals), settings.flipV ? "true" : "false");
    return settings;
}

std::optional<ModelData> LoadModelFile(std::string_view modelPath) {
    RegisterBuiltinModelLoaders();
    const std::string normalized = model_util::NormalizePath(modelPath);
    if (normalized.empty()) {
        GS_LOG_ERROR("ModelLoader: 模型路径为空");
        return std::nullopt;
    }
    const std::string assetsRoot = AssetPaths::AssetsRoot().value_or("");
    const std::string absolutePath = model_util::ResolveAbsolute(normalized, assetsRoot);
    if (!model_util::IsAbsolutePath(normalized) && assetsRoot.empty()) {
        GS_LOG_ERROR("ModelLoader: 资源根不可用，无法加载 {}", modelPath);
        return std::nullopt;
    }
    const ModelImportSettings settings = LoadModelImportSettings(absolutePath);
    return LoadModelFile(normalized, settings);
}

std::optional<ModelData> LoadModelFile(std::string_view modelPath,
                                       const ModelImportSettings& settings) {
    RegisterBuiltinModelLoaders();
    const std::string normalized = model_util::NormalizePath(modelPath);
    if (normalized.empty()) {
        GS_LOG_ERROR("ModelLoader: 模型路径为空");
        return std::nullopt;
    }
    const std::string assetsRoot = AssetPaths::AssetsRoot().value_or("");
    const std::string absolutePath = model_util::ResolveAbsolute(normalized, assetsRoot);
    if (!model_util::IsAbsolutePath(normalized) && assetsRoot.empty()) {
        GS_LOG_ERROR("ModelLoader: 资源根不可用，无法加载 {}", modelPath);
        return std::nullopt;
    }

    for (const auto& loader : LoaderRegistry()) {
        if (loader != nullptr && loader->CanLoad(absolutePath)) {
            auto data = loader->Load(absolutePath, assetsRoot, settings);
            if (data) {
                return data;
            }
            // 已匹配格式的导入器失败：明确报错，不再尝试其它格式。
            GS_LOG_ERROR("ModelLoader: '{}' 由导入器 {} 加载失败", modelPath, loader->Name());
            return std::nullopt;
        }
    }
    GS_LOG_ERROR("ModelLoader: 不支持的模型格式 '{}'（支持 .obj / .gltf / .glb）", modelPath);
    return std::nullopt;
}

} // namespace gs
