#pragma once

#include <memory>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace eva {

class ITexture;

// 呈现目标矩形（窗口像素坐标，左下原点——与 glViewport 一致）。
struct PresentRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

// 整数倍缩放 + 居中的纯数学部分。
//
// 规则：scale = max(1, min(windowW / srcW, windowH / srcH))，剩余空间两侧均分。
// 例：320×240 → 1280×720 得 scale=3、目标 960×720、x=160；
//     320×240 → 1280×800 得 scale=3、目标 960×720、y=40（上下各 40 黑边）。
//
// 为什么必须是**整数**倍：非整数倍放大时，一个源像素会落到 1.5 个屏幕像素上，
// 相邻像素的边界位置不一致，画面出现"有的像素宽 1 格、有的宽 2 格"的抖动感。
// 宁可留黑边，也不要糊。
//
// 源比窗口还大时（例如窗口被缩到 200×150），scale 仍取 1，
// 返回的矩形会超出窗口（x/y 为负）—— 由 glViewport 自然裁掉，居中显示。
[[nodiscard]] constexpr PresentRect ComputePresentRect(Extent2D source,
                                                       Extent2D window) noexcept {
    if (source.IsEmpty() || window.IsEmpty()) {
        return PresentRect{};
    }

    const int scaleX = window.width / source.width;
    const int scaleY = window.height / source.height;
    int scale = (scaleX < scaleY) ? scaleX : scaleY;
    if (scale < 1) {
        scale = 1;
    }

    PresentRect rect;
    rect.width = source.width * scale;
    rect.height = source.height * scale;
    rect.x = (window.width - rect.width) / 2;
    rect.y = (window.height - rect.height) / 2;
    return rect;
}

// ---- 反向映射：窗口坐标 → 虚拟分辨率坐标 ------------------------------------
//
// 为什么需要它：
//   `IInput` 给的鼠标坐标是**窗口逻辑像素**（左上原点），而游戏内容画在 320×240 的
//   离屏纹理上，中间隔着"整数倍缩放 + 居中黑边"。任何"点一下屏幕上的按钮"都必须先
//   做这次换算。换算里有三个必踩的坑，所以收成一个函数而不是让每个调用点自己写：
//
//   1. **y 轴方向相反**：PresentRect 是给 glViewport 用的，y 从窗口**底边**往上量；
//      鼠标的 y 从**顶边**往下量。少减这一下，点击会上下镜像——而且在 16:9 窗口上
//      因为 r.y == 0 恰好看不出来，换成 1280×800 就全错。
//   2. **必须用浮点除**：缩放是整数倍，但点可以落在像素中间。整数除会把 1119/3
//      截成 373，而正确答案是 319.67（虚拟像素）。
//   3. **黑边不要夹**：把越界值 clamp 到边界，会让"点了黑边"被误判成"点了 UI 最左一列"。
//      这里如实返回越界值，命中判断交给 IsInsideVirtual。
//
// 返回虚拟坐标，**可能越界**（点在了黑边上）。source 或 window 为空时返回 (0,0)，
// 此时 IsInsideVirtual 必然为 false，调用方不需要额外判空。
[[nodiscard]] inline glm::vec2 WindowToVirtual(const glm::vec2& windowPos, Extent2D source,
                                               Extent2D window) noexcept {
    const PresentRect rect = ComputePresentRect(source, window);
    if (rect.width <= 0 || rect.height <= 0) {
        return glm::vec2{0.0f, 0.0f};
    }

    const float scale = static_cast<float>(rect.width) / static_cast<float>(source.width);

    // PresentRect.y 是从窗口底边量起的偏移，先换算成"画面顶边距窗口顶边"的距离。
    // 注意这里没有假设矩形居中——居中时 topY 恰好等于 rect.y，但那是巧合，
    // 将来若改成"贴左上角呈现"，依赖居中写死的代码会静默错位。
    const float imageTop = static_cast<float>(window.height) -
                           static_cast<float>(rect.y + rect.height);

    return glm::vec2{(windowPos.x - static_cast<float>(rect.x)) / scale,
                     (windowPos.y - imageTop) / scale};
}

// 虚拟坐标是否落在画面内。
// 用半开区间 [0, size)：虚拟像素的编号是 0..size-1，右/下边界属于画面外。
// 这与"鼠标点在 319.9 仍算第 319 列内"一致——点像素的**中心**才算命中。
[[nodiscard]] inline bool IsInsideVirtual(const glm::vec2& virtualPos, Extent2D source) noexcept {
    return virtualPos.x >= 0.0f && virtualPos.y >= 0.0f &&
           virtualPos.x < static_cast<float>(source.width) &&
           virtualPos.y < static_cast<float>(source.height);
}

// 呈现器：把离屏纹理按整数倍画到窗口上，四周补黑边。
//
// 它只做"把一张纹理贴到窗口"这一件事，不认识 Application、Layer、相机。
// 将来 M6 的 UI 需要在**窗口原生分辨率**上绘制，做法是在 Present 之后再画一遍，
// 而不是让 Present 兼管 UI——所以这里不接受"额外的绘制回调"。
class IPresenter {
public:
    virtual ~IPresenter() = default;

    IPresenter(const IPresenter&) = delete;
    IPresenter& operator=(const IPresenter&) = delete;

    // windowSize 是窗口的物理像素尺寸（IWindow::Size()）。
    // 内部会：清整窗为黑 → 算目标矩形 → 设视口 → 画一个全屏三角形。
    // 调用前应已解绑 FBO（绑定默认帧缓冲）。
    virtual void Present(const ITexture& source, Extent2D windowSize) const = 0;

    [[nodiscard]] virtual bool IsValid() const noexcept = 0;

protected:
    IPresenter() = default;
};

// 创建呈现器。内部编一个极简的"贴图"着色器（源码内建，不读文件）。
// 失败返回 nullptr。
[[nodiscard]] std::unique_ptr<IPresenter> CreatePresenter();

} // namespace eva
