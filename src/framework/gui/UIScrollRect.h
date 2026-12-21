#pragma once

#include <string_view>

#include <glm/glm.hpp>

#include "framework/Component.h"

namespace gs::gui {

// UIScrollRect：视图矩形裁剪 + 拖拽/滚轮滚动（RectMask2D 语义）。
//
// 组件挂在「视口实体」上；它的 UILayout 矩形就是裁剪窗口，后代 UI 元素作为内容。
// 每帧布局时先按原有锚点解析子树，再统计内容包围盒、夹取 scrollOffset，并把偏移量
// 平移到全部后代 worldRect 上；超出视口的后代 quad/字形在提交渲染前按视口做 CPU
// 裁剪（与视口求交并重算 UV），不依赖模板测试。
//
// scrollOffset 是运行时状态（不序列化）：表示加到后代矩形上的位移（UI 单位）。
// 初始 (0,0)，向下滚动内容时 y 为负；场景重载/停止播放后自然归零。
class UIScrollRect final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIScrollRect"; }

    // 允许滚动的轴（默认只纵向）。
    bool horizontal = false;
    bool vertical = true;
    // 滚轮一格（yOffset=1）对应的滚动距离，UI 单位。
    float wheelStep = 48.0f;

    // ---- 运行时状态（不序列化）----
    glm::vec2 scrollOffset{0.0f, 0.0f};
    Rect viewportRect{};
    Rect contentRect{};
    glm::vec2 minOffset{0.0f, 0.0f};
    glm::vec2 maxOffset{0.0f, 0.0f};
    bool contentOverflow = false;

    [[nodiscard]] bool CanScroll() const noexcept;
    // 按当前夹取范围加上位移；返回偏移是否真的发生变化。
    bool ScrollBy(const glm::vec2& deltaUi) noexcept;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
