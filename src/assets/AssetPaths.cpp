#include "assets/AssetPaths.h"

#include "core/Log.h"

#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

namespace eva {
namespace {

namespace fs = std::filesystem;

constexpr int kMaxUpLevels = 5;

// 读取环境变量。与 Log.cpp 里的同名逻辑重复了一份，但只有十几行；
// 等第三处需要时再抽到 platform/Env.h。
std::optional<std::string> GetEnv(std::string_view name) {
#if defined(_WIN32)
    char* buffer = nullptr;
    std::size_t size = 0;
    const std::string key{name};
    if (_dupenv_s(&buffer, &size, key.c_str()) != 0 || buffer == nullptr) {
        std::free(buffer);
        return std::nullopt;
    }
    std::string value{buffer};
    std::free(buffer);
    return value;
#else
    const std::string key{name};
    const char* value = std::getenv(key.c_str());
    return value != nullptr ? std::optional<std::string>{value} : std::nullopt;
#endif
}

// 从当前工作目录向上找 assets/。先查 cwd 本身，再逐级查父目录。
std::optional<std::string> DetectRoot() {
    std::error_code error;
    fs::path dir = fs::current_path(error);
    if (error) {
        EVA_LOG_ERROR("获取当前工作目录失败: {}", error.message());
        return std::nullopt;
    }

    for (int level = 0; level <= kMaxUpLevels; ++level) {
        const fs::path candidate = dir / "assets";
        if (fs::is_directory(candidate, error) && !error) {
            return candidate.generic_string();   // 统一 '/' 分隔
        }
        error.clear();

        const fs::path parent = dir.parent_path();
        if (parent == dir) {
            break;   // 已到根目录
        }
        dir = parent;
    }

    return std::nullopt;
}

std::optional<std::string> g_Root;
bool g_Resolved = false;
bool g_LoggedMissing = false;

std::optional<std::string> ResolveRoot() {
    // 环境变量优先，但必须真的是目录，否则退回自动探测。
    if (const auto env = GetEnv("EVA_ASSETS"); env && !env->empty()) {
        std::error_code error;
        if (fs::is_directory(fs::path(*env), error) && !error) {
            return env;
        }
        EVA_LOG_WARN("EVA_ASSETS 指向的目录不存在，忽略: {}", *env);
    }

    return DetectRoot();
}

} // namespace

std::optional<std::string> AssetPaths::AssetsRoot() {
    if (!g_Resolved) {
        g_Root = ResolveRoot();
        g_Resolved = true;

        if (g_Root) {
            EVA_LOG_INFO("资源根目录: {}", *g_Root);
        } else if (!g_LoggedMissing) {
            EVA_LOG_ERROR("未找到 assets/ 目录（可用 EVA_ASSETS 指定绝对路径）");
            g_LoggedMissing = true;
        }
    }

    return g_Root;
}

std::string AssetPaths::PathOf(std::string_view relative) {
    const auto root = AssetsRoot();
    if (!root) {
        return {};
    }

    std::string result = *root;
    if (!result.empty() && result.back() != '/') {
        result.push_back('/');
    }

    // 允许调用方写 "/textures/x.png" 或 "textures/x.png"，避免出现双斜杠。
    if (!relative.empty() && relative.front() == '/') {
        relative.remove_prefix(1);
    }

    result.append(relative);
    return result;
}

void AssetPaths::SetRootForTests(std::string root) {
    if (root.empty()) {
        // 清除覆盖，下次调用重新自动探测。
        g_Root.reset();
        g_Resolved = false;
        g_LoggedMissing = false;
        return;
    }

    g_Root = std::move(root);
    g_Resolved = true;
    g_LoggedMissing = false;
}

} // namespace eva
