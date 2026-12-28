#pragma once

#include <cstddef>
#include <vector>

#include "core/Types.h"

namespace gs {

// CPU 侧图像：解码后的像素数据。
// 只是数据载体——不持有纹理、不认识 OpenGL；上传到 GPU 是 Texture 的事。
//
// 内存布局：行优先（row-major），原点在左上角，y 轴向下。
// 这与 CONVENTIONS 的"屏幕坐标 y 向下"一致，采样时不需要在脑中翻转。
// M17.4：16bit 灰度高度图（单通道 u16，行优先、左上原点，与 Image 同约定）。
struct Image16Gray {
    int width = 0;
    int height = 0;
    std::vector<u16> pixels; // 长度 = width * height

    [[nodiscard]] bool Empty() const noexcept {
        return width <= 0 || height <= 0 || pixels.size() <
               static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }

    [[nodiscard]] u16 PixelAt(int x, int y) const noexcept {
        return pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                      static_cast<std::size_t>(x)];
    }
};

struct Image {
    int width = 0;
    int height = 0;
    int channels = 0;          // 1=灰度, 2=灰度+alpha, 3=RGB, 4=RGBA
    std::vector<u8> pixels;    // 长度 = width * height * channels

    [[nodiscard]] bool Empty() const noexcept {
        return width <= 0 || height <= 0 || channels <= 0 || pixels.empty();
    }

    // 返回该像素第一个分量的地址，相邻分量间隔为 channels。
    // 不检查越界：这是给内部循环用的热点函数，坐标由调用方保证。
    // 越界访问是未定义行为，不是"安全返回空"。
    [[nodiscard]] const u8* PixelAt(int x, int y) const noexcept {
        const std::size_t index =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
             static_cast<std::size_t>(x)) *
            static_cast<std::size_t>(channels);
        return pixels.data() + index;
    }

    [[nodiscard]] u8* PixelAt(int x, int y) noexcept {
        return const_cast<u8*>(static_cast<const Image*>(this)->PixelAt(x, y));
    }
};

} // namespace gs
