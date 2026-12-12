#pragma once

#include <cmath>
#include <string>
#include <string_view>

#include "core/Types.h"

namespace eva {

// 图块集（Tiled 的 tileset）。
//
// 与 TextureAtlas 同一套思路：**不持有纹理**，只描述"某个 gid 对应图片的哪个区域"。
// 纹理由 ResourceManager 拥有（路径去重、指针稳定），地图只存 gid 数组。
//
// 为什么 gid 而不是 (col,row)：
//   Tiled 导出的是全局 gid，一张地图可以引用多个图块集，靠 firstGid 划分归属。
//   存 gid 意味着"换一套图块集只改 JSON"，代码里的地图数据不用动。
//
// gid 的规则（Tiled 约定）：
//   - 0 表示空格，即该格没有图块，通常是"可走"；
//   - >= 1 是图块编号，落在哪个图块集由 firstGid 决定；
//   - gid 的高 3 位（0x80000000 / 0x40000000 / 0x20000000）是水平翻转、垂直翻转、
//     对角翻转标志。**必须由加载器剥掉**再存进 Tilemap，否则取模算出来的位置会错到
//     十万八千里之外——这是 Tiled 集成最常见的坑。
class Tileset {
public:
    // 来自 Tiled JSON 的字段，默认值对应 16px 图块、单图块集从 gid 1 开始。
    std::string name;
    // 图片路径，相对地图文件解析（Tiled 的约定）。加载时交给 ResourceManager。
    std::string image;

    u32 firstGid = 1;
    i32 tileWidth = 16;
    i32 tileHeight = 16;
    // 每行多少个图块。Tiled 必填，缺了就无法从 gid 反算 UV。
    i32 columns = 1;
    // 图块总数。0 表示未知，此时行数按 imageSize 推。
    i32 tileCount = 0;
    // 图片像素尺寸。0 表示未知，此时按 columns × tileWidth 推。
    // Tiled 1.5+ 会导出 imagewidth/imageheight；老文件没有，所以两条路都要能走。
    Extent2D imageSize{0, 0};

    // 本图块集是否拥有该 gid。gid == 0（空格）永远返回 false。
    [[nodiscard]] bool Owns(u32 gid) const noexcept {
        return gid >= firstGid && (tileCount <= 0 || gid < firstGid + static_cast<u32>(tileCount));
    }

    // 图片里一共有几行图块。
    // 优先按 tileCount 算（它才是图块数的权威来源），未知时退回图片高度。
    [[nodiscard]] i32 Rows() const noexcept {
        if (columns <= 0) {
            return 0;
        }
        if (tileCount > 0) {
            return (tileCount + columns - 1) / columns;   // 向上取整：最后一行可能不满
        }
        if (imageSize.height > 0 && tileHeight > 0) {
            return imageSize.height / tileHeight;
        }
        return 0;
    }

    // 本图块集对应图片的像素尺寸。Tiled 没给 imageSize 时按格数反推，
    // 给 ResourceManager 加载前校验"图片尺寸与 JSON 是否一致"用。
    [[nodiscard]] Extent2D ImageSize() const noexcept {
        if (imageSize.width > 0 && imageSize.height > 0) {
            return imageSize;
        }
        return Extent2D{columns * tileWidth, Rows() * tileHeight};
    }

    // gid → 归一化 UV（0..1），可直接赋给 Sprite::uv。
    //
    // 返回归一化而不是像素：Sprite::uv 收的就是 0..1（见 render/Sprite.h），
    // 在这里转一次，比让每个调用方各除一遍图片宽高更不容易错。
    //
    // gid 不属于本图块集、或图块集字段残缺时返回整图 UV —— 地图数据坏了也该看见东西，
    // 让"贴图错"表现得像错，而不是像"那格什么都没有"。
    [[nodiscard]] Rect UvOf(u32 gid) const noexcept {
        const i32 rows = Rows();
        if (columns <= 0 || rows <= 0 || !Owns(gid)) {
            return Rect{0.0f, 0.0f, 1.0f, 1.0f};
        }

        const u32 local = gid - firstGid;
        const i32 col = static_cast<i32>(local % static_cast<u32>(columns));
        const i32 row = static_cast<i32>(local / static_cast<u32>(columns));

        const f32 cellW = 1.0f / static_cast<f32>(columns);
        const f32 cellH = 1.0f / static_cast<f32>(rows);
        return Rect{static_cast<f32>(col) * cellW, static_cast<f32>(row) * cellH, cellW, cellH};
    }

    // 地图里一格在世界中的像素尺寸。图块本来就不一定是正方形，所以分开给。
    [[nodiscard]] Extent2D TileExtent() const noexcept {
        return Extent2D{tileWidth, tileHeight};
    }
};

// 从 gid 里剥掉翻转标志，得到真实的图块编号。
// 放在这一层而不是 Tilemap：凡是吃 gid 的地方都要先剥，遗漏一次就会查错图块。
constexpr u32 kGidFlipHorizontal = 0x80000000u;
constexpr u32 kGidFlipVertical = 0x40000000u;
constexpr u32 kGidFlipDiagonal = 0x20000000u;
constexpr u32 kGidMask = 0x1FFFFFFFu;

[[nodiscard]] constexpr u32 StripGidFlags(u32 gid) noexcept { return gid & kGidMask; }
[[nodiscard]] constexpr bool IsFlippedHorizontally(u32 gid) noexcept {
    return (gid & kGidFlipHorizontal) != 0;
}
[[nodiscard]] constexpr bool IsFlippedVertically(u32 gid) noexcept {
    return (gid & kGidFlipVertical) != 0;
}
// 对角翻转：Tiled 用它表示"先转置再翻转"，配合前两个标志可以表达 8 种朝向。
// 垂直切片先不支持（16×16 图块里用不到旋转），但保留判断，免得将来忘了它存在。
[[nodiscard]] constexpr bool IsFlippedDiagonally(u32 gid) noexcept {
    return (gid & kGidFlipDiagonal) != 0;
}

} // namespace eva
