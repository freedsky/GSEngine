#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace eva {

class ITexture;
class IShader;
struct ShaderSource;

// 资源缓存：路径 → GPU 资源，同一路径只加载一次，返回**稳定指针**。
//
// 为什么需要它：
//   Sprite 只借用一个 `const ITexture*`（不持有所有权，见 render/Sprite.h）。
//   如果没有一个明确的宿主，"我画的这张图谁负责活着"就没有答案——
//   局部 shared_ptr 一出作用域，精灵里的指针就悬空了。
//   ResourceManager 就是这个宿主：它按路径持有资源，调用方只借指针。
//
// **全引擎只有一份实例**（M6.3 起）：由 Application 持有，通过
// `EngineContext::resources` 交给各层。早期版本是"每层一个"，代价是同一张
// 2048×1024 的字体图集被解码两次、上传两次（多占 8MB），而热重载只刷新其中一份。
//
// 所有权与生命周期规则：
//   1. 返回的指针对 Load 之后一直有效，直到 Clear() 或 ResourceManager 析构；
//   2. 指针在 map 扩容后仍然有效——对象在堆上，map 只移动 shared_ptr，不移动对象；
//   3. 不做引用计数、不自动卸载：**Clear() 只允许 Application 在关机时调用**，
//      且必须在所有 Layer Detach 之后。层里调 Clear 会把别人的纹理一起打瞎；
//   4. 必须在 GL 上下文销毁之前 Clear 或析构，否则 glDeleteTextures 作用在已失效的上下文上；
//   5. 非线程安全，只在主线程加载阶段使用。
//
// 分层：本类属于 foundation，可以使用 assets（解码）与 render（上传），
// 但不认识窗口、Layer、场景。
class ResourceManager {
public:
    ResourceManager() = default;

    ResourceManager(const ResourceManager&) = delete;
    ResourceManager& operator=(const ResourceManager&) = delete;
    ResourceManager(ResourceManager&&) = delete;
    ResourceManager& operator=(ResourceManager&&) = delete;

    // 加载纹理。relativePath 相对于 assets/（例如 "textures/player.png"）；
    // 传入绝对路径（含 ':' 或以 '/' 开头）时按原样使用，不再拼接资源根。
    //
    // 同一路径重复调用返回同一指针，不会重复解码或上传。
    // 失败返回 nullptr 并记录日志；**失败不缓存**，下次调用会重新尝试
    // （磁盘上后放的文件、或先设置 EVA_ASSETS 再重试，都能生效）。
    [[nodiscard]] const ITexture* LoadTexture(std::string_view relativePath);

    // 加载着色器。key 是缓存键（通常就是 name，例如 "sprite"）。
    // 源码由调用方提供——render 层不读文件这条约定在这里同样成立，
    // 读 .vert/.frag 是调用方（或未来 ShaderLibrary）的事。
    [[nodiscard]] const IShader* LoadShader(std::string_view key,
                                            const ShaderSource& source);

    // ---- 热重载（M5.4）----
    // 重新解码并**原地**更新已加载的纹理：指针不变，所有 Sprite 继续有效。
    // relativePath 必须与当初 LoadTexture 用的键一致；未加载过 → 返回 false。
    //
    // 失败**保留旧内容**：美术存到一半的文件、临时写坏的 png 都不该让画面变空白。
    bool ReloadTexture(std::string_view relativePath);

    // 重载全部已加载的纹理，返回成功条数（控制台 `reload textures` 用）。
    // 用 std::size_t 而不是 eva::usize：本头文件不依赖 core/Types.h，
    // 为了一个返回类型多拉一层包含不值得（与 TextureCount() 保持一致）。
    std::size_t ReloadAllTextures();

    // 释放全部资源。之后所有先前返回的指针都失效。
    // 只在"所有使用这些资源的 Layer 都已 Detach"之后调用。
    void Clear();

    [[nodiscard]] std::size_t TextureCount() const noexcept {
        return m_Textures.size();
    }
    [[nodiscard]] std::size_t ShaderCount() const noexcept {
        return m_Shaders.size();
    }

    // 是否已加载（用于调试面板；不影响缓存行为）。
    [[nodiscard]] bool HasTexture(std::string_view relativePath) const;

private:
    // 两种都用 shared_ptr 而不是 unique_ptr<ITexture>：
    //   shared_ptr 的删除器在构造时已经类型擦除，头文件里只需要前向声明。
    //   若用 unique_ptr，本类的析构函数就必须定义在能看到完整类型的 .cpp 里
    //   （否则包含本头文件的 TU 会实例化一个删不掉不完整类型的析构）。
    std::unordered_map<std::string, std::shared_ptr<ITexture>> m_Textures;
    std::unordered_map<std::string, std::shared_ptr<IShader>> m_Shaders;
};

} // namespace eva
