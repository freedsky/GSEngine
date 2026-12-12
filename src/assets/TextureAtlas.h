#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "core/Types.h"

namespace eva {

// 图集里的一帧。
//
// uv 是**归一化**的 0..1 子矩形，可以直接赋给 Sprite::uv：
//   sprite.uv = frame->uv;
// size 是该帧的**像素**尺寸（不是世界单位），用于按原尺寸摆位或做碰撞盒；
// 要不要按像素尺寸 1:1 显示，由游戏的缩放策略决定。
struct AtlasFrame {
    Rect uv{0.0f, 0.0f, 1.0f, 1.0f};
    Extent2D size{0, 0};
};

// 图集：帧名 → UV + 像素尺寸。
//
// **不持有纹理**，这是刻意的：
//   - 纹理由 ResourceManager 拥有（指针稳定、按路径去重）；
//   - 图集只描述"这张图的哪个区域是哪个帧"，属于纯数据，可拷贝、可缓存、可单测；
//   - 若图集也持纹理，同一张图就可能被两处持有，"谁先释放"立刻变成问题。
//
// 因此构造时需要图集的像素尺寸（W×H）来归一化 UV，通常来自：
//     const ITexture* tex = resources.LoadTexture("textures/atlas.png");
//     auto atlas = TextureAtlas::LoadFromFile("atlases/world.json",
//                                            {tex->Width(), tex->Height()});
// 这样既不必在 JSON 里依赖 meta.size，也不用为了拿尺寸再解码一次图片。
//
// UV 约定：v 不翻转。帧的 (x,y) 以图片左上角为原点，
// 与 Image 解码、Camera2D 的 y 向下保持一致（见 docs/CONVENTIONS.md）。
class TextureAtlas {
public:
    TextureAtlas() = default;

    // 解析 JSON 文本。支持 Aseprite 的两种导出格式：
    //   1. Hash：  { "frames": { "slime_0": { "frame": {"x","y","w","h"} } } }
    //   2. Array： { "frames": [ { "filename": "slime_0", "frame": {...} } ] }
    // atlasSize 为 0 或负数、JSON 非法、frames 缺失时返回 nullopt 并记录原因。
    [[nodiscard]] static std::optional<TextureAtlas> LoadFromJson(
        std::string_view json, Extent2D atlasSize);

    // 读文件后解析。path 相对于 assets/（绝对路径按原样使用）。
    [[nodiscard]] static std::optional<TextureAtlas> LoadFromFile(
        std::string_view path, Extent2D atlasSize);

    // 找不到该帧返回 nullptr（并记录一次警告，避免拼错名字时静默无图）。
    [[nodiscard]] const AtlasFrame* Get(std::string_view name) const;

    // 只查表、不告警。用于"有就用、没有就退回整图"的可选路径。
    [[nodiscard]] bool Contains(std::string_view name) const;

    [[nodiscard]] std::size_t FrameCount() const noexcept { return m_Frames.size(); }
    [[nodiscard]] bool Empty() const noexcept { return m_Frames.empty(); }

private:
    std::unordered_map<std::string, AtlasFrame> m_Frames;
};

} // namespace eva
