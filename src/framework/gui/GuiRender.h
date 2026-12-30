#pragma once

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Entity.h"
#include "framework/gui/GuiTree.h"
#include "render/Camera2D.h"
#include "render/Camera3D.h"

namespace gs {

class IRenderer2D;
class IRenderer3D;
class Scene;
class TextRenderer;
class FontData;
class ITexture;
class Mesh;

} // namespace gs

namespace gs::gui {

// GuiRender.cpp 内部的 CPU 裁剪代理（实现 IRenderer2D）。
class GuiClipRenderer;

// UI 专用渲染层：200–250 留给 UI，255 留给编辑器选中框。
// 避免与 SpriteRenderer 的 0..255 常见层（尤其 100）冲突。
inline constexpr u8 kDefaultUILayer = 200;

// 一次 RenderUI 内部的渲染上下文（由 GuiRender 构造，传给每个 UGraphic::Draw）。
// 只借用渲染器与文本渲染器，不持有所有权。
struct GuiRenderContext {
    IRenderer2D* renderer = nullptr;
    TextRenderer* textRenderer = nullptr;
    GuiClipRenderer* clipper = nullptr;
    u8 layer = kDefaultUILayer;

    // 当前绘制实体与交互染色（无 UIInteractive 时 tint 恒为 1；有则按状态色/常态色比值染色）。
    EntityId entity{};
    glm::vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    bool hasGraphic = false;
    // 所属 UIRoot.defaultTexture 的运行时绑定（UIImage 缺省纹理回退）。
    const ITexture* rootDefaultTexture = nullptr;

    // 当前 TextRenderer 已绑定的字体（避免每段文本重复 SetFont）。
    const FontData* boundFont = nullptr;
    const ITexture* boundFontTexture = nullptr;

    [[nodiscard]] bool HasRenderer() const noexcept { return renderer != nullptr; }

    // 向渲染器申请一段连续 order（九宫格一次申请 9 个，保证顺序稳定）。
    [[nodiscard]] u16 AllocateOrders(u16 count);

    // 提交一个 UI 空间四边形：texture 非空 = 贴图（uvRect 归一化）；为空 = 纯色块。
    void SubmitQuad(const Rect& destRect, const Rect& uvRect, const ITexture* texture,
                    const glm::vec4& color, u16 order);

    // 确保 TextRenderer 绑定到指定字体与图集纹理。失败返回 false。
    [[nodiscard]] bool EnsureFont(const FontData* font, const ITexture* texture);

    // 推送/弹出一层裁剪矩形（与栈顶求交；空裁剪拒绝提交）。
    void PushClipRect(const Rect& clipRect);
    void PopClipRect();
};

// 运行时世界指针来源（由宿主按播放态/视图注入；空 = 仅 Overlay 可命中）。
struct UiWorldPointerSource;

// ScreenSpaceCamera 目标相机快照与解析器（宿主每帧注入；GuiRender 不读场景 Camera 组件）。
// 宿主把 targetCamera 解析为实体 + Camera 组件 + Transform 后填写 snapshot.camera 的位姿/投影；
// 宽高比由 ApplyLayout 按 UISystem::Viewport() 统一覆写（与渲染视口同源）。
struct UiCameraSnapshot {
    Camera3D camera{};
    // 宿主兜底到编辑器视图相机时设 <1（画布缩小预览，避免铺满遮挡编辑视野）；真实场景相机恒 1。
    float previewScale = 1.0f;
};

enum class UiCameraResolveResult : u8 {
    Ok = 0,            // 目标有效（targetCamera 为空 = 自动 FindActive 命中）
    FallbackToActive,  // 显式引用悬挂（实体不存在），宿主已回落 Camera::FindActive
    Invalid,           // 无可用目标（禁止/非 Camera/自动无相机）：该画布不绘制
};

using UiCameraResolveFn = UiCameraResolveResult (*)(void* context, EntityId targetCamera,
                                                     UiCameraSnapshot& outSnapshot);

struct UiCameraResolver {
    void* context = nullptr;
    UiCameraResolveFn resolve = nullptr;
};

void SetUiCameraResolver(const UiCameraResolver& resolver);
void ClearUiCameraResolver();
[[nodiscard]] UiCameraResolver CurrentUiCameraResolver();

// 编辑器 2D 视图的 ScreenSpaceCamera 屏幕空间预览开关：
// 启用时 ScreenSpaceCamera 画布按参考分辨率布局、以视口高度适配居中绘制/命中（与 Overlay 一样
// 可在 2D 视图看到并点选）；未启用时走目标相机 3D 平面（RenderUIWorld3D / 3D 射线）。
// 宿主（SceneViewPanel）在 2D 视图设置、3D 视图清除；UISystem::Reset 清空。
void SetUiSsCamera2DPreview(bool enabled);
[[nodiscard]] bool HasUiSsCamera2DPreview() noexcept;

// 统一命中条目：entity 为命中元素，canvasRoot 为其所属 UIRoot，uiPoint 为该画布 UI 空间坐标。
struct UiHit {
    EntityId entity{};
    EntityId canvasRoot{};
    glm::vec2 uiPoint{0.0f, 0.0f};
};

// 把视口像素指针换算到指定画布 UI 空间：
//   Overlay → 像素 / runtimeScale；2D 预览开关下的 ScreenSpaceCamera → 视口高度适配居中映射；
//   WorldSpace/ScreenSpaceCamera → 经相机来源 + 解算 canvasWorld 求交。
// 无有效来源/画布不可解算返回 false。
[[nodiscard]] bool ResolveCanvasPointerUI(Entity& canvasRoot, const glm::vec2& pointerViewportPx,
                                          const UiWorldPointerSource& source,
                                          glm::vec2& outUiPoint);

// 统一命中入口：Overlay 命中链整体在前，非 Overlay 世界画布命中链在后（各自后画优先）。
// 渲染与拾取共用 ApplyLayout 解算的 canvasWorld/canvasPerUnit。
void CollectUIHitsUnified(const UiTree& tree, const glm::vec2& pointerViewportPx,
                          const UiWorldPointerSource& source, std::vector<UiHit>& outHits);

// 构造 UI 屏幕空间相机：
//   视口像素尺寸 vp，缩放 scale（UI 单位 → 屏幕像素），坐标原点左上、y 向下。
//   相机只由视口和 UIRoot 缩放决定，与场景相机完全独立。
[[nodiscard]] Camera2D MakeCanvasCamera(const Extent2D& viewport, float scale);

// 按当前 UISystem::Viewport() 自全部 UIRoot 自顶向下重算 UILayout 运行时矩形。
// 编辑态不跑 Scene::Update，所以这里不依赖组件 Update；节点量级下全量重算足够快，
// 也没有脏标记漏置的问题。
void UpdateLayout(Scene& scene, TextRenderer* textRenderer = nullptr);

// 同上，并复用/回填调用方持有的 UiTree，供命中测试等后续步骤复用同一次遍历。
void UpdateLayout(Scene& scene, UiTree& tree, TextRenderer* textRenderer = nullptr);

// 绘制全部 UIRoot 子树。
//   - Overlay 画布：每个 UIRoot 一个独立屏幕空间 BeginScene/EndScene 段（与 Unity
//     Screen Space - Overlay 一致：编辑器 Scene 视图与运行时都铺屏、忽略 Transform 与相机）。
//   - WorldSpace 画布：用调用方传入的 worldCamera 按世界坐标绘制（E5 接入；worldCamera 为空则跳过并告警）。
//   - ScreenSpaceCamera 画布：由 RenderUIWorld3D 的 3D 段绘制（此处跳过）。
// 调用前宿主必须先 UISystem::BeginFrame(viewport)。textRenderer 可为空（此时不画文本）。
void RenderUI(Scene& scene, IRenderer2D& renderer, TextRenderer* textRenderer = nullptr,
              u8 layer = kDefaultUILayer, const Camera2D* worldCamera = nullptr);

// 按当前布局做精确拾取：返回 viewportPx 下最上层可见 UI 实体（含裁剪判断），
// 没有命中返回空 EntityId。编辑器场景视图用它优先于世界拾取。
[[nodiscard]] EntityId PickUIEntity(Scene& scene, const glm::vec2& viewportPx);

// World Space 拾取：worldPoint 为世界坐标，逆变换到各 WorldSpace 画布 UI 空间后命中（最上层优先）。
[[nodiscard]] EntityId PickUIEntityWorld(Scene& scene, const glm::vec2& worldPoint);

// World Space 拾取（真 3D，E6.5）：世界射线与各 WorldSpace 画布平面求交 → 命中。
[[nodiscard]] EntityId PickUIEntityWorld3D(Scene& scene, const glm::vec3& rayOrigin,
                                           const glm::vec3& rayDir);

// 把画布（WorldSpace / ScreenSpaceCamera）的可视元素作为 3D 四边形提交
// （E6.1：UIImage；E6.2：UIText 逐字形）。需在渲染目标已清深度、且宿主已绘制完 3D 网格之后
// 再调用（共享深度、可被比画布平面更近的 3D 物体遮挡，也可遮挡更远物体）。
void RenderUIWorld3D(Scene& scene, IRenderer3D& renderer, const Mesh& unitQuad,
                     TextRenderer* textRenderer = nullptr);

} // namespace gs::gui
