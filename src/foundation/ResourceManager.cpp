#include "foundation/ResourceManager.h"

#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "assets/AssetPaths.h"
#include "assets/FontData.h"
#include "assets/Image.h"
#include "assets/loaders/BmFontLoader.h"
#include "assets/loaders/StbImageLoader.h"
#include "core/Log.h"
#include "render/Shader.h"
#include "render/Texture.h"

namespace gs {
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
    return LoadTextureInternal(relativePath, relativePath, false);
}

const ITexture* ResourceManager::LoadTiledTexture(std::string_view relativePath) {
    if (relativePath.empty()) {
        GS_LOG_WARN("ResourceManager::LoadTiledTexture: 路径为空");
        return nullptr;
    }
    const std::string key = std::string(relativePath) + "#tiled";
    if (const auto it = m_Textures.find(key); it != m_Textures.end()) {
        return it->second.get();
    }
    const std::string path =
        IsAbsolutePath(relativePath) ? std::string(relativePath) : AssetPaths::PathOf(relativePath);
    if (path.empty()) {
        if (LogOnceForFailure(key)) {
            GS_LOG_ERROR("ResourceManager: 资源根不可用，无法加载 {}", relativePath);
        }
        return nullptr;
    }
    const auto image = LoadImage(path, 4);
    if (!image) {
        return nullptr;
    }
    TextureDesc desc;
    desc.filter = TextureFilter::Linear;
    desc.wrap = TextureWrap::Repeat;
    desc.mipmap = true;
    auto texture = CreateTexture(*image, desc);
    if (!texture) {
        if (LogOnceForFailure(key)) {
            GS_LOG_ERROR("ResourceManager: 平铺纹理上传失败: {}", path);
        }
        return nullptr;
    }
    const int width = texture->Width();
    const int height = texture->Height();
    const auto [it, inserted] = m_Textures.emplace(key, std::move(texture));
    if (!inserted) {
        return it->second.get();
    }
    GS_LOG_INFO("平铺纹理已加载: {} ({}x{}, Linear/Repeat/Mipmap)", relativePath, width, height);
    return it->second.get();
}

const ITexture* ResourceManager::LoadTextureFromImage(std::string_view cacheKey,
                                                     const Image& image) {
    if (cacheKey.empty()) {
        GS_LOG_WARN("ResourceManager::LoadTextureFromImage: 缓存键为空");
        return nullptr;
    }
    const std::string key(cacheKey);
    if (const auto it = m_Textures.find(key); it != m_Textures.end()) {
        return it->second.get();
    }
    if (image.Empty()) {
        GS_LOG_WARN("ResourceManager::LoadTextureFromImage: 图像数据为空: {}", key);
        return nullptr;
    }

    // 与 LoadTexture 相同的默认采样约定：2D 像素图最近邻 + 边缘钳制。
    TextureDesc desc;
    auto texture = CreateTexture(image, desc);
    if (!texture) {
        if (LogOnceForFailure(key)) {
            GS_LOG_ERROR("ResourceManager: 内嵌纹理上传失败: {}", key);
        }
        return nullptr;
    }

    const int width = texture->Width();
    const int height = texture->Height();
    const auto [it, inserted] = m_Textures.emplace(key, std::move(texture));
    if (!inserted) {
        return it->second.get();
    }
    GS_LOG_INFO("内嵌纹理已加载: {} ({}x{})", key, width, height);
    return it->second.get();
}

const ITexture* ResourceManager::LoadFontAtlas(const FontData& font) {
    const std::string_view pagePath = font.PagePath();
    if (pagePath.empty()) {
        GS_LOG_WARN("ResourceManager::LoadFontAtlas: 字体图集路径为空");
        return nullptr;
    }
    if (!font.Smooth()) {
        return LoadTextureInternal(pagePath, pagePath, false);
    }
    // 抗锯齿字形在缩小时必须线性采样，否则细笔画会被最近邻直接跳过；
    // 放大时仍用最近邻，保持位图字体的清晰度。
    const std::string smoothKey = std::string(pagePath) + "#smooth";
    return LoadTextureInternal(pagePath, smoothKey, true);
}

const ITexture* ResourceManager::LoadTextureInternal(std::string_view relativePath,
                                                     std::string_view cacheKey,
                                                     bool linearMinify) {
    if (relativePath.empty()) {
        GS_LOG_WARN("ResourceManager::LoadTexture: 路径为空");
        return nullptr;
    }

    const std::string key(cacheKey);

    // 命中缓存：不做任何 IO，直接返回同一指针。
    if (const auto it = m_Textures.find(key); it != m_Textures.end()) {
        return it->second.get();
    }

    const std::string path =
        IsAbsolutePath(relativePath) ? std::string(relativePath) : AssetPaths::PathOf(relativePath);
    if (path.empty()) {
        // PathOf 返回空串表示资源根不可用（没有 assets/ 且没有 GS_ASSETS）。
        if (LogOnceForFailure(key)) {
            GS_LOG_ERROR("ResourceManager: 资源根不可用，无法加载 {}", relativePath);
        }
        return nullptr;
    }

    // 解码：LoadImage 内部已记录"文件打不开/不是合法图片"的原因，这里不重复报。
    const auto image = LoadImage(path, 4);
    if (!image) {
        return nullptr;
    }

    TextureDesc desc;
    desc.filter = linearMinify ? TextureFilter::LinearMinify : TextureFilter::Nearest;
    auto texture = CreateTexture(*image, desc);
    if (!texture) {
        if (LogOnceForFailure(key)) {
            GS_LOG_ERROR("ResourceManager: 纹理上传失败: {}", path);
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

    GS_LOG_INFO("纹理已加载: {} ({}x{}{})", relativePath, width, height,
                linearMinify ? ", LinearMinify" : "");
    return it->second.get();
}

const FontData* ResourceManager::LoadFont(std::string_view relativePath) {
    if (relativePath.empty()) {
        GS_LOG_WARN("ResourceManager::LoadFont: 路径为空");
        return nullptr;
    }

    const std::string key(relativePath);
    if (const auto it = m_Fonts.find(key); it != m_Fonts.end()) {
        return it->second.get();
    }

    auto font = BmFontLoader::LoadFromFile(relativePath);
    if (!font) {
        if (LogOnceForFailure("font:" + key)) {
            GS_LOG_ERROR("ResourceManager: 字体加载失败: {}", key);
        }
        return nullptr; // 失败不缓存：修正文件后下一次调用可重试
    }

    const int glyphs = static_cast<int>(font->GlyphCount());
    const int pixelSize = font->PixelSize();
    auto shared = std::make_shared<FontData>(std::move(*font));
    const auto [it, inserted] = m_Fonts.emplace(key, std::move(shared));
    if (!inserted) {
        return it->second.get();
    }

    GS_LOG_INFO("字体已加载: {} ({} 字形, {}px)", key, glyphs, pixelSize);
    return it->second.get();
}

const IShader* ResourceManager::LoadShader(std::string_view key,
                                          const ShaderSource& source) {
    if (key.empty()) {
        GS_LOG_WARN("ResourceManager::LoadShader: key 为空");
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
            GS_LOG_ERROR("ResourceManager: 着色器创建失败: {}", cacheKey);
        }
        return nullptr;
    }
    std::shared_ptr<IShader> shared(std::move(shader));

    const auto [it, inserted] = m_Shaders.emplace(cacheKey, std::move(shared));
    if (!inserted) {
        return it->second.get();
    }

    GS_LOG_INFO("着色器已编译: {}", cacheKey);
    return it->second.get();
}

bool ResourceManager::ReloadTexture(std::string_view relativePath) {
    if (relativePath.empty()) {
        GS_LOG_WARN("ResourceManager::ReloadTexture: 路径为空");
        return false;
    }

    const std::string key(relativePath);
    const auto it = m_Textures.find(key);
    if (it == m_Textures.end()) {
        // 没加载过的资源不存在"重载"这回事。不在这里顺手 Load：
        // 热重载的触发源是文件变化，静默加载一个从没被用到的资源只会浪费显存。
        GS_LOG_WARN("ResourceManager::ReloadTexture: {} 尚未加载，忽略", key);
        return false;
    }

    // 字体图集的平滑缓存键带 "#smooth" 后缀，去掉后再拼资源路径。
    constexpr std::string_view kSmoothSuffix = "#smooth";
    std::string_view filePath = relativePath;
    if (filePath.size() > kSmoothSuffix.size() &&
        filePath.substr(filePath.size() - kSmoothSuffix.size()) == kSmoothSuffix) {
        filePath.remove_suffix(kSmoothSuffix.size());
    }
    const std::string path = IsAbsolutePath(filePath) ? std::string(filePath) : AssetPaths::PathOf(filePath);
    if (path.empty()) {
        GS_LOG_ERROR("ResourceManager: 资源根不可用，无法重载 {}", key);
        return false;
    }

    const auto image = LoadImage(path, 4);
    if (!image) {
        // 只报这一次：解码失败时旧纹理原封不动，画面不会变白。
        GS_LOG_ERROR("ResourceManager: 重载解码失败 {}（旧纹理保留）", key);
        return false;
    }

    ITexture* texture = it->second.get();
    const int oldWidth = texture->Width();
    const int oldHeight = texture->Height();

    if (!texture->Upload(*image)) {
        GS_LOG_ERROR("ResourceManager: 重载上传失败 {}", key);
        return false;
    }

    GS_LOG_INFO("纹理已重载: {} ({}x{}{})", key, image->width, image->height,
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

    GS_LOG_INFO("资源重载: {}/{} 张纹理", succeeded, keys.size());
    return succeeded;
}
void ResourceManager::Clear() {
    const std::size_t textures = m_Textures.size();
    const std::size_t shaders = m_Shaders.size();
    const std::size_t fonts = m_Fonts.size();

    // 先字体再纹理/着色器：字体只持有 CPU 侧度量与图集 UV，不涉及 GL 资源。
    m_Fonts.clear();
    // 真正的删除发生在各自的析构里（glDeleteTextures / glDeleteProgram），
    // 所以**必须在 GL 上下文仍有效时调用**。
    m_Textures.clear();
    m_Shaders.clear();

    if (textures != 0 || shaders != 0 || fonts != 0) {
        GS_LOG_INFO("ResourceManager 已释放 {} 张纹理、{} 个着色器、{} 个字体", textures,
                     shaders, fonts);
    }
}

bool ResourceManager::HasTexture(std::string_view relativePath) const {
    // unordered_map 在 C++20 还不支持异构查找（只有有序容器支持），
    // 所以这里要构造一个临时 string。路径都很短，走 SSO，不分配堆内存。
    if (m_Textures.find(std::string(relativePath)) != m_Textures.end()) {
        return true;
    }
    const std::string smoothKey = std::string(relativePath) + "#smooth";
    return m_Textures.find(smoothKey) != m_Textures.end();
}

const ITexture* ResourceManager::GetMissingTexturePlaceholder() {
    // 8x8 双色棋盘格（洋红/深灰），放大采样时醒目，便于一眼定位"这里贴图丢了"。
    static constexpr const char* kKey = "placeholder://missing_texture";
    Image image;
    image.width = 8;
    image.height = 8;
    image.channels = 4;
    image.pixels.resize(static_cast<std::size_t>(image.width * image.height * 4));
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            const bool odd = (((x / 2) + (y / 2)) & 1) != 0;
            u8* pixel = image.PixelAt(x, y);
            pixel[0] = odd ? static_cast<u8>(230) : static_cast<u8>(30); // R
            pixel[1] = 30;                                               // G
            pixel[2] = odd ? static_cast<u8>(230) : static_cast<u8>(30); // B
            pixel[3] = 255;                                              // A
        }
    }
    return LoadTextureFromImage(kKey, image);
}

bool ResourceManager::UnloadTexture(std::string_view relativePath) {
    if (relativePath.empty()) {
        return false;
    }
    const auto it = m_Textures.find(std::string(relativePath));
    if (it == m_Textures.end()) {
        return false;
    }
    m_Textures.erase(it);
    return true;
}

} // namespace gs
