#pragma once

#include <charconv>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "core/Types.h"
#include "framework/tilemap/Tileset.h"

namespace eva {

// 地图里的一个矩形对象（传送点、出生点、宝箱位置）。
//
// 坐标是**像素**而不是格子：这是 Tiled 的惯例，矩形对象可以任意摆放（不受格子约束）。
// 需要格子坐标时调用方自己除以 tileSize —— 在数据结构里存一份"换算后的格子坐标"
// 会让两者可能不同步，而不同步的表现是"传送位置差半格"，肉眼极难判定。
struct MapObject {
    std::string name;
    std::string type;  // Tiled 的 class/type，例如 "portal" / "spawn"
    Rect bounds;       // 像素，左上原点

    // 自定义属性。Tiled 导出的 value 有 string / int / bool / float 四种类型，
    // 这里一律存字符串：属性表是**开放集合**（地图作者随便加），
    // 用联合类型或者变体会让"加一个属性"变成改代码。
    std::map<std::string, std::string> properties;

    [[nodiscard]] std::string_view Property(std::string_view key) const {
        const auto it = properties.find(std::string(key));
        return (it == properties.end()) ? std::string_view{} : std::string_view{it->second};
    }

    // 取整数属性，缺失或不是数字时返回 fallback。
    // 用 from_chars 而不是 stoi：stoi 会抛异常，而地图数据写坏了不该让进程退出。
    [[nodiscard]] int IntProperty(std::string_view key, int fallback = 0) const {
        const std::string_view text = Property(key);
        if (text.empty()) {
            return fallback;
        }
        int value = fallback;
        const char* first = text.data();
        const char* last = text.data() + text.size();
        const std::from_chars_result result = std::from_chars(first, last, value);
        if (result.ec != std::errc{} || result.ptr != last) {
            return fallback;
        }
        return value;
    }

    [[nodiscard]] bool BoolProperty(std::string_view key, bool fallback = false) const {
        const std::string_view text = Property(key);
        if (text == "true" || text == "1") {
            return true;
        }
        if (text == "false" || text == "0") {
            return false;
        }
        return fallback;
    }
};

// 一个图块层。ground / decor / collision 都是它。
struct TileLayer {
    std::string name;
    i32 width = 0;   // 单位：格
    i32 height = 0;
    bool visible = true;
    f32 opacity = 1.0f;

    // 行优先，size == width * height。0 表示"这一格没有图块"。
    // 翻转标志已在加载时剥掉（见 Tileset.h 的 StripGidFlags），所以可以直接当编号用。
    std::vector<u32> gids;

    // 越界返回 0（= 空），让调用方不必每次先判边界。
    [[nodiscard]] u32 At(i32 x, i32 y) const noexcept {
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return 0;
        }
        const usize index = static_cast<usize>(y) * static_cast<usize>(width) +
                            static_cast<usize>(x);
        return (index < gids.size()) ? gids[index] : 0;
    }
};

// 一张地图：尺寸 + 若干图块层 + 若干对象 + 若干图块集。
//
// **只描述数据，不碰渲染**：它不知道纹理、VAO、相机。
// "画出来"是 TilemapRenderer 的事。这条分界让 Tilemap 可单测、可缓存、可序列化。
class Tilemap {
public:
    // 碰撞层约定：该层非 0 即不可走。名字写死是刻意的——
    // 可配置意味着"地图 A 用 collision、地图 B 用 block"，
    // 而后者的错误表现是"角色能穿墙"，排查时几乎不会想到去查配置。
    static constexpr std::string_view kCollisionLayer = "collision";

    // ---- 尺寸 ----
    [[nodiscard]] i32 Width() const noexcept { return m_Width; }
    [[nodiscard]] i32 Height() const noexcept { return m_Height; }
    [[nodiscard]] Extent2D TileSize() const noexcept {
        return Extent2D{m_TileWidth, m_TileHeight};
    }
    // 整张地图的像素尺寸：相机钳制、小地图缩放都用它。
    [[nodiscard]] Extent2D PixelSize() const noexcept {
        return Extent2D{m_Width * m_TileWidth, m_Height * m_TileHeight};
    }
    [[nodiscard]] bool Empty() const noexcept { return m_Width <= 0 || m_Height <= 0; }

    // ---- 图层 ----
    [[nodiscard]] const std::vector<TileLayer>& Layers() const noexcept { return m_Layers; }

    // 找不到返回 nullptr —— 图层名是地图作者写的，拼错很常见，
    // 返回空引用或者默认层只会把错误藏起来。
    [[nodiscard]] const TileLayer* FindLayer(std::string_view name) const {
        for (const TileLayer& layer : m_Layers) {
            if (layer.name == name) {
                return &layer;
            }
        }
        return nullptr;
    }

    // ---- 对象 ----
    [[nodiscard]] const std::vector<MapObject>& Objects() const noexcept { return m_Objects; }

    // 按 type 过滤（传送点 "portal"、出生点 "spawn"）。
    // 返回指针而不是拷贝：对象可能带一长串属性，复制纯属浪费。
    [[nodiscard]] std::vector<const MapObject*> ObjectsOfType(std::string_view type) const {
        std::vector<const MapObject*> found;
        for (const MapObject& object : m_Objects) {
            if (object.type == type) {
                found.push_back(&object);
            }
        }
        return found;
    }

    // ---- 图块 ----
    [[nodiscard]] bool InBounds(i32 x, i32 y) const noexcept {
        return x >= 0 && y >= 0 && x < m_Width && y < m_Height;
    }

    // 指定图层的图块编号；没有该层或越界返回 0。
    [[nodiscard]] u32 GidAt(std::string_view layer, i32 x, i32 y) const {
        const TileLayer* found = FindLayer(layer);
        return (found == nullptr) ? 0 : found->At(x, y);
    }

    // 该格是否不可走。
    // **越界也算不可走**：让"走出地图边缘"和"撞墙"走同一条分支，
    // 移动代码就不用为边界写特殊情况（那种情况最容易漏测）。
    [[nodiscard]] bool IsBlocked(i32 x, i32 y) const {
        if (!InBounds(x, y)) {
            return true;
        }
        return GidAt(kCollisionLayer, x, y) != 0;
    }

    // ---- 图块集 ----
    [[nodiscard]] const std::vector<Tileset>& Tilesets() const noexcept { return m_Tilesets; }

    // gid → 所属图块集。
    // 多图块集时按 firstGid **降序**找第一个 Owns 的：Tileset::Owns 在 tileCount
    // 未知时只有下界，顺序遍历会让第一个图块集吞掉后面所有 gid。
    [[nodiscard]] const Tileset* TilesetOf(u32 gid) const noexcept {
        if (gid == 0) {
            return nullptr;
        }
        const Tileset* best = nullptr;
        for (const Tileset& tileset : m_Tilesets) {
            if (!tileset.Owns(gid)) {
                continue;
            }
            if (best == nullptr || tileset.firstGid > best->firstGid) {
                best = &tileset;
            }
        }
        return best;
    }

    // ---- 构造接口（加载器与单测用）----
    // 不设 friend 而是公开的 Set*/Add*：单测要能手搓一张 3×3 地图验碰撞，
    // 用 friend 会逼那个测试也去构造一整个加载器。
    void SetSize(i32 width, i32 height, i32 tileWidth, i32 tileHeight) {
        m_Width = width;
        m_Height = height;
        m_TileWidth = tileWidth;
        m_TileHeight = tileHeight;
    }

    void AddTileset(Tileset tileset) { m_Tilesets.push_back(std::move(tileset)); }

    // 返回引用，由调用方填 gids（加载器逐层解压，单测逐格摆）。
    // 这里顺手把 width/height/gids 一起分配好，避免调用方忘了 resize 数组。
    TileLayer& AddLayer(std::string name) {
        TileLayer& layer = m_Layers.emplace_back();
        layer.name = std::move(name);
        layer.width = m_Width;
        layer.height = m_Height;
        if (m_Width > 0 && m_Height > 0) {
            layer.gids.assign(static_cast<usize>(m_Width) * static_cast<usize>(m_Height), 0);
        }
        return layer;
    }

    void AddObject(MapObject object) { m_Objects.push_back(std::move(object)); }

    void Clear() {
        m_Width = 0;
        m_Height = 0;
        m_Layers.clear();
        m_Tilesets.clear();
        m_Objects.clear();
    }

private:
    i32 m_Width = 0;
    i32 m_Height = 0;
    i32 m_TileWidth = 16;
    i32 m_TileHeight = 16;
    std::vector<TileLayer> m_Layers;
    std::vector<Tileset> m_Tilesets;
    std::vector<MapObject> m_Objects;
};

} // namespace eva
