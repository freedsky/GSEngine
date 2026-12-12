#include "foundation/ResourceManager.h"

#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "assets/AssetPaths.h"
#include "assets/Image.h"
#include "assets/loaders/StbImageLoader.h"
#include "core/Log.h"
#include "render/Shader.h"
#include "render/Texture.h"

namespace eva {
namespace {

// 绝对路径：Windows 盘符（"D:/..."）或 POSIX 根（"/..."）。
// 判断放在这里而不是调用方，是因为"路径写法"属于资源层的职责——
// 上层只需要说"我要 textures/player.png"。
bool IsAbsolutePath(std::string_view path) noexcept {
    if (path.empty()) {
        return false;
    }
    if (path.front() == '/') {
        return true;
    }
    return path.size() >= 2 && path[1] == ':';
}

// 加载失败的日志去重。
// 失败**不缓存**（改了文件重跑就能成功），但日志要防刷屏：
// 如果调用方在每帧重试，同一条错误会在 330fps 下把其它日志冲掉。
// 这是一个"只关心诊断"的全局状态，与资源缓存本身无关。
bool LogOnceForFailure(std::string_view path) {
    static std::unordered_set<std::string> logged;
    return logged.emplace(path).second;
}

} // namespace

const ITexture* ResourceManager::LoadTexture(std::string_view relativePath) {
    if (relativePath.empty()) {
        EVA_LOG_WARN("ResourceManager::LoadTexture: 路径为空");
        return nullptr;
    }

    const std::string key(relativePath);

    // 命中缓存：不做任何 IO，直接返回同一指针。
    if (const auto it = m_Textures.find(key); it != m_Textures.end()) {
        return it->second.get();
    }

    const std::string path =
        IsAbsolutePath(relativePath) ? key : AssetPaths::PathOf(relativePath);
    if (path.empty()) {
        // PathOf 返回空串表示资源根不可用（没有 assets/ 且没有 EVA_ASSETS）。
        if (LogOnceForFailure(key)) {
            EVA_LOG_ERROR("ResourceManager: 资源根不可用，无法加载 {}", key);
        }
        return nullptr;
    }

    // 解码：LoadImage 内部已记录"文件打不开/不是合法图片"的原因，这里不重复报。
    const auto image = LoadImage(path, 4);
    if (!image) {
        return nullptr;
    }

    auto texture = CreateTexture(*image);
    if (!texture) {
        if (LogOnceForFailure(key)) {
            EVA_LOG_ERROR("ResourceManager: 纹理上传失败: {}", path);
        }
        return nullptr;
    }

    const int width = texture->Width();
    const int height = texture->Height();

    // texture 是 shared_ptr<ITexture>；emplace 只移动控制块，不移动对象，
    // 所以 get() 得到的地址在 map 扩容后依然有效。
    const auto [it, inserted] = m_Textures.emplace(key, std::move(texture));
    if (!inserted) {
        // 理论上不可达（前面已查过缓存）；若发生说明有并发调用。
        return it->second.get();
    }

    EVA_LOG_INFO("纹理已加载: {} ({}x{})", key, width, height);
    return it->second.get();
}

const IShader* ResourceManager::LoadShader(std::string_view key,
                                          const ShaderSource& source) {
    if (key.empty()) {
        EVA_LOG_WARN("ResourceManager::LoadShader: key 为空");
        return nullptr;
    }

    const std::string cacheKey(key);
    if (const auto it = m_Shaders.find(cacheKey); it != m_Shaders.end()) {
        return it->second.get();
    }

    // CreateShader 返回 unique_ptr；转成 shared_ptr 存起来，
    // 这样头文件里的容器声明不需要看到 IShader 的完整定义。
    auto shader = CreateShader(source);
    if (!shader) {
        if (LogOnceForFailure(cacheKey)) {
            EVA_LOG_ERROR("ResourceManager: 着色器创建失败: {}", cacheKey);
        }
        return nullptr;
    }
    std::shared_ptr<IShader> shared(std::move(shader));

    const auto [it, inserted] = m_Shaders.emplace(cacheKey, std::move(shared));
    if (!inserted) {
        return it->second.get();
    }

    EVA_LOG_INFO("着色器已编译: {}", cacheKey);
    return it->second.get();
}

bool ResourceManager::ReloadTexture(std::string_view relativePath) {
    if (relativePath.empty()) {
        EVA_LOG_WARN("ResourceManager::ReloadTexture: 路径为空");
        return false;
    }

    const std::string key(relativePath);
    const auto it = m_Textures.find(key);
    if (it == m_Textures.end()) {
        // 没加载过的资源不存在"重载"这回事。不在这里顺手 Load：
        // 热重载的触发源是文件变化，静默加载一个从没被用到的资源只会浪费显存。
        EVA_LOG_WARN("ResourceManager::ReloadTexture: {} 尚未加载，忽略", key);
        return false;
    }

    const std::string path =
        IsAbsolutePath(relativePath) ? key : AssetPaths::PathOf(relativePath);
    if (path.empty()) {
        EVA_LOG_ERROR("ResourceManager: 资源根不可用，无法重载 {}", key);
        return false;
    }

    const auto image = LoadImage(path, 4);
    if (!image) {
        // 只报这一次：解码失败时旧纹理原封不动，画面不会变白。
        EVA_LOG_ERROR("ResourceManager: 重载解码失败 {}（旧纹理保留）", key);
        return false;
    }

    ITexture* texture = it->second.get();
    const int oldWidth = texture->Width();
    const int oldHeight = texture->Height();

    if (!texture->Upload(*image)) {
        EVA_LOG_ERROR("ResourceManager: 重载上传失败 {}", key);
        return false;
    }

    EVA_LOG_INFO("纹理已重载: {} ({}x{}{})", key, image->width, image->height,
                 (oldWidth == image->width && oldHeight == image->height)
                     ? ""
                     : ", 尺寸变化，图集 UV 需要重新算");
    return true;
}

std::size_t ResourceManager::ReloadAllTextures() {
    // 先把 key 抄出来再重载：ReloadTexture 只改纹理内容、不动 map，
    // 但"遍历容器 + 容器内对象可能触发别的加载"这种组合以后容易出事，
    // 抄一份字符串的代价可以忽略。
    std::vector<std::string> keys;
    keys.reserve(m_Textures.size());
    for (const auto& pair : m_Textures) {
        keys.push_back(pair.first);
    }

    usize succeeded = 0;
    for (const std::string& key : keys) {
        if (ReloadTexture(key)) {
            ++succeeded;
        }
    }

    EVA_LOG_INFO("资源重载: {}/{} 张纹理", succeeded, keys.size());
    return succeeded;
}
void ResourceManager::Clear() {
    const std::size_t textures = m_Textures.size();
    const std::size_t shaders = m_Shaders.size();

    // 先纹理后着色器：两者互不依赖，顺序只是为了让日志好读。
    // 真正的删除发生在各自的析构里（glDeleteTextures / glDeleteProgram），
    // 所以**必须在 GL 上下文仍有效时调用**。
    m_Textures.clear();
    m_Shaders.clear();

    if (textures != 0 || shaders != 0) {
        EVA_LOG_INFO("ResourceManager 已释放 {} 张纹理、{} 个着色器", textures,
                     shaders);
    }
}

bool ResourceManager::HasTexture(std::string_view relativePath) const {
    // unordered_map 在 C++20 还不支持异构查找（只有有序容器支持），
    // 所以这里要构造一个临时 string。路径都很短，走 SSO，不分配堆内存。
    return m_Textures.find(std::string(relativePath)) != m_Textures.end();
}

} // namespace eva
