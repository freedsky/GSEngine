#pragma once

#include <cstddef>
#include <cstdint>

namespace eva {

// ---- 基础整数 / 浮点别名 ----------------------------------------------------
// 引擎内部统一使用固定宽度类型，避免 int / long 在不同平台上的差异。

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

using f32 = float;
using f64 = double;

using usize = std::size_t;
using isize = std::ptrdiff_t;

// ---- Extent2D --------------------------------------------------------------
// 宽高（像素）。用于窗口尺寸、纹理尺寸、视口。

struct Extent2D {
    int width = 0;
    int height = 0;

    [[nodiscard]] constexpr bool IsEmpty() const noexcept {
        return width <= 0 || height <= 0;
    }

    [[nodiscard]] constexpr int Area() const noexcept {
        return IsEmpty() ? 0 : width * height;
    }
};

constexpr bool operator==(const Extent2D& lhs, const Extent2D& rhs) noexcept {
    return lhs.width == rhs.width && lhs.height == rhs.height;
}

constexpr bool operator!=(const Extent2D& lhs, const Extent2D& rhs) noexcept {
    return !(lhs == rhs);
}

// ---- Rect ------------------------------------------------------------------
// 轴对齐矩形，单位：像素。坐标约定见 docs/CONVENTIONS.md：
// 原点左上，x 向右，y 向下。Contains 使用左闭右开区间。

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    [[nodiscard]] constexpr float Right() const noexcept { return x + width; }
    [[nodiscard]] constexpr float Bottom() const noexcept { return y + height; }

    [[nodiscard]] constexpr bool IsEmpty() const noexcept {
        return width <= 0.0f || height <= 0.0f;
    }

    [[nodiscard]] constexpr bool Contains(float px, float py) const noexcept {
        return px >= x && px < Right() && py >= y && py < Bottom();
    }
};

constexpr bool operator==(const Rect& lhs, const Rect& rhs) noexcept {
    return lhs.x == rhs.x && lhs.y == rhs.y &&
           lhs.width == rhs.width && lhs.height == rhs.height;
}

constexpr bool operator!=(const Rect& lhs, const Rect& rhs) noexcept {
    return !(lhs == rhs);
}

} // namespace eva

// 显式标记"参数未使用"，避免 /W4 下的 C4100。
#define EVA_UNUSED(value) ((void)(value))
