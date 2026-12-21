#pragma once

#include <string>
#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {
class ITexture;
}

namespace gs::gui {

enum class UIRootScaleMode : u8 {
    ConstantPixel = 0,       // 1 UI 单位恒等于 1 屏幕像素（默认，与旧 HUD 直觉一致）
    MatchWidthOrHeight = 1,  // Unity CanvasScaler 的 matchWidthOrHeight：按参考分辨率对数插值
};

[[nodiscard]] const char* UIRootScaleModeToString(UIRootScaleMode mode) noexcept;
[[nodiscard]] bool ParseUIRootScaleMode(std::string_view text, UIRootScaleMode& out) noexcept;

// 画布渲染模式（M8.4 §8.4.1）：形式化 Unity Canvas 的 Render Mode 概念，本期只实现 Overlay。
// Overlay = 屏幕空间叠加（独立屏幕相机、永远画在世界之上，与 Unity「Screen Space - Overlay」一致）；
// Camera Space / World Space 登记为扩展位，Parse 暂不识别（读到未知值回落 Overlay + 告警一次）。
enum class UIRootRenderMode : u8 {
    Overlay = 0,
};

[[nodiscard]] const char* UIRootRenderModeToString(UIRootRenderMode mode) noexcept;
[[nodiscard]] bool ParseUIRootRenderMode(std::string_view text, UIRootRenderMode& out) noexcept;

// UIRoot：一棵 UI 子树的画布根。
//
// 屏幕空间相机：UI 始终画在独立于场景相机的屏幕空间里（参考 Unity UGUI 的
// Screen Space - Overlay）。UIRoot 不持有相机；每帧由 gui::RenderUI 按
// 「视口像素尺寸 + 本组件算出的 scale」构造临时 Camera2D（BeginScene/EndScene），
// 所以游戏相机跟随/缩放不会带动 HUD。
//
// 视口尺寸由宿主每帧注入（UISystem::BeginFrame）：编辑器传场景视图 FBO 尺寸，
// 游戏层传窗口尺寸；framework/gui 不查询窗口系统。
class UIRoot final : public Component {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIRoot"; }

    glm::vec2 referenceResolution{1280.0f, 720.0f};
    UIRootScaleMode scaleMode = UIRootScaleMode::ConstantPixel;
    // 渲染模式：本期恒 Overlay（枚举留 CameraSpace / WorldSpace 扩展位）。
    // 序列化为 "renderMode"（字符串）；缺字段按 Overlay 读入（旧场景零改动），未知值回落 + 告警一次。
    UIRootRenderMode renderMode = UIRootRenderMode::Overlay;
    // 仅 MatchWidthOrHeight 生效：0 = 完全按宽匹配，1 = 完全按高匹配，0.5 = 对数权重折中。
    float match = 0.5f;
    // 可选：本画布下 UIImage 缺省纹理（相对资源根目录；空 = 使用纯色回退）。
    std::string defaultTexturePath;

    // ---- 每帧布局解析结果（运行时，不序列化）----
    float runtimeScale = 1.0f;
    Rect canvasRect{};
    const ITexture* defaultTexture = nullptr; // 由资源绑定层按 defaultTexturePath 解析

    [[nodiscard]] float ResolveScale(Extent2D viewport) const;
    [[nodiscard]] Rect ResolveCanvasRect(Extent2D viewport) const;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
