#pragma once

#include "core/Types.h"

/*
* 颜色工具类
* 用于定义系统颜色变量、修改等操作
* 返回Color结构体
*/

namespace eva {

// sRGB 颜色，四个分量都是 0..1 的浮点数。
// 2D 像素风不做 Gamma 校正，颜色值直接进着色器（见 docs/CONVENTIONS.md）。
// 这是一个聚合结构体：没有构造函数，直接用 {r, g, b, a} 初始化。
struct Color {
    f32 r = 0.0f;
    f32 g = 0.0f;
    f32 b = 0.0f;
    f32 a = 1.0f;   // 不透明

    // 0..255 的字节值 -> 0..1 的浮点。这是所有工厂函数的公共底座。
    [[nodiscard]] static constexpr Color FromBytes(u8 red, u8 green, u8 blue,
                                                  u8 alpha = 255) noexcept {
        return {static_cast<f32>(red) / 255.0f,
                static_cast<f32>(green) / 255.0f,
                static_cast<f32>(blue) / 255.0f,
                static_cast<f32>(alpha) / 255.0f};
    }

    [[nodiscard]] static constexpr Color RGB(u8 red, u8 green, u8 blue) noexcept {
        return FromBytes(red, green, blue, 255);
    }

    [[nodiscard]] static constexpr Color RGBA(u8 red, u8 green, u8 blue, u8 alpha) noexcept {
        return FromBytes(red, green, blue, alpha);
    }

    // 0xRRGGBB 格式的十六进制颜色，例如 0x1B2838。
    [[nodiscard]] static constexpr Color Hex(u32 rgb, u8 alpha = 255) noexcept {
        return FromBytes(static_cast<u8>((rgb >> 16) & 0xFFu),
                         static_cast<u8>((rgb >> 8) & 0xFFu),
                         static_cast<u8>(rgb & 0xFFu),
                         alpha);
    }

    [[nodiscard]] static constexpr Color White() noexcept { return {1.0f, 1.0f, 1.0f, 1.0f}; }
    [[nodiscard]] static constexpr Color Black() noexcept { return {0.0f, 0.0f, 0.0f, 1.0f}; }
    [[nodiscard]] static constexpr Color Transparent() noexcept { return {0.0f, 0.0f, 0.0f, 0.0f}; }

    // 线性插值，t 会被钳制到 0..1。
    [[nodiscard]] static constexpr Color Lerp(const Color& from, const Color& to,
                                              f32 t) noexcept {
        const f32 u = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        return {from.r + (to.r - from.r) * u,
                from.g + (to.g - from.g) * u,
                from.b + (to.b - from.b) * u,
                from.a + (to.a - from.a) * u};
    }
};

// 逐分量精确相等。只适合比较常量（如 Color::White()）；
// 运行时算出来的颜色用浮点比较会有精度误差，不要用它做"近似相等"判断。
constexpr bool operator==(const Color& lhs, const Color& rhs) noexcept {
    return lhs.r == rhs.r && lhs.g == rhs.g && lhs.b == rhs.b && lhs.a == rhs.a;
}

constexpr bool operator!=(const Color& lhs, const Color& rhs) noexcept {
    return !(lhs == rhs);
}

} // namespace eva
