#pragma once

#include <string>
#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"
#include "framework/Entity.h"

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

// 画布渲染模式（M8.4 §8.4.1）：形式化 Unity Canvas 的 Render Mode 概念。
// Overlay = 屏幕空间叠加（独立屏幕相机、永远画在世界之上，与 Unity「Screen Space - Overlay」一致）；
// WorldSpace = 世界坐标平面画布（E5 接入、E6 真 3D 渲染/拾取）；
// ScreenSpaceCamera 仅保留枚举与序列化识别，渲染路径暂按 Overlay 处理，待后续落地。
enum class UIRootRenderMode : u8 {
    Overlay = 0,
    ScreenSpaceCamera = 1, // 预留：随真 3D（E6）落地，本质为贴相机的 WorldSpace
    WorldSpace = 2,        // 世界坐标中的平面画布（E5 接入，E6 真 3D）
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

    // World Space 画布缩放：UI 单位 → 世界单位的比例（世界画布尺寸 = referenceResolution × worldScale）。
    // 仅 WorldSpace 生效；Overlay 忽略。实际世界尺寸还会再乘所在实体的世界缩放。
    // 默认 0.5：让默认 1280×720 画布在世界里约 640×360 单位（可见、成块）；按场景需要调整。
    float worldScale = 0.5f;

    // Screen Space - Camera（E3）：画布跟随目标相机、钉在相机前方 planeDistance 处并按视锥重缩放。
    // targetCamera 为空（0）= 自动取 Camera::FindActive；显式引用失效（悬挂）时宿主回落 FindActive。
    // 组件不持相机指针（铁律）；序列化仅在 renderMode == screenSpaceCamera 时输出新键。
    EntityId targetCamera{};
    float planeDistance = 5.0f; // 须 > 0；非法值钳到默认 5.0 + WARN 一次

    // ---- 每帧布局解析结果（运行时，不序列化）----
    float runtimeScale = 1.0f;
    Rect canvasRect{};
    const ITexture* defaultTexture = nullptr; // 由资源绑定层按 defaultTexturePath 解析

    // World Space 运行时画布平面（由 ApplyLayout 从所在实体 Transform 解算，不序列化）：
    //   世界坐标 = worldOrigin + Rz(worldRotation) * ((uiPoint - worldPivot) * worldPerUnit)
    bool worldPlaneValid = false;
    glm::vec2 worldOrigin{0.0f, 0.0f};
    glm::vec2 worldPivot{0.0f, 0.0f};   // 画布中心（UI 单位）
    float worldPerUnit = 1.0f;           // UI 单位 → 世界单位（含 worldScale × 实体世界缩放）
    float worldRotation = 0.0f;          // 绕视轴（z）旋转，弧度

    // 统一画布世界解算出口（运行时，不序列化）：WorldSpace 来自所在实体 Transform，
    // ScreenSpaceCamera 由宿主注入的相机快照解算；渲染、3D 拾取、UI 指针换算共用。
    bool canvasWorldValid = false;
    glm::mat4 canvasWorld{1.0f};
    float canvasPerUnit = 1.0f; // UI 单位 → canvasWorld 局部单位

    [[nodiscard]] float ResolveScale(Extent2D viewport) const;
    [[nodiscard]] Rect ResolveCanvasRect(Extent2D viewport) const;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

// 实体引用编解码上下文（SceneSerializer 保存/加载期间安装）：
//   encode(EntityId) → 存档实体序号（0 = 空/不在表内）；decode(序号) → EntityId（0/找不到 → 空）。
// 未安装时 ToJson/FromJson 读写内存原始句柄（打包 u64），供组件字段撤销快照无损还原。
struct UIRootEntityRefCodec {
    u32 (*encode)(EntityId id, void* context) = nullptr;
    EntityId (*decode)(u32 serial, void* context) = nullptr;
    void* context = nullptr;
};

// 安装并返回先前的编解码器（RAII 恢复用）。
[[nodiscard]] UIRootEntityRefCodec SetUIRootEntityRefCodec(const UIRootEntityRefCodec& codec);

} // namespace gs::gui
