#include "editor/core/UiSelfTest.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "core/Event.h"
#include "editor/core/EditorActions.h"
#include "editor/core/SceneCommands.h"
#include "editor/core/ScenePicking.h"
#include "editor/core/UiCameraResolve.h"
#include "editor/core/UndoStack.h"
#include "framework/Components.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/gui/GuiRender.h"
#include "framework/gui/UIButton.h"
#include "framework/gui/UILayout.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UIScrollRect.h"
#include "framework/gui/UISlider.h"
#include "framework/gui/UISystem.h"
#include "render/Camera2D.h"
#include "render/Camera3D.h"

namespace gs::editor {
namespace {

struct TestContext {
    int checks = 0;
    int failures = 0;

    void Check(bool ok, const char* what, int line) {
        ++checks;
        if (!ok) {
            ++failures;
            std::printf("[UiSelfTest] FAIL (line %d): %s\n", line, what);
        }
    }
};

#define UI_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

constexpr int kViewportW = 800;
constexpr int kViewportH = 600;

Camera3D MakeTestCamera() {
    Camera3D camera;
    camera.SetPosition(glm::vec3{0.0f, 0.0f, 5.0f});
    camera.SetTarget(glm::vec3{0.0f, 0.0f, 0.0f});
    camera.SetUp(glm::vec3{0.0f, 1.0f, 0.0f});
    camera.SetPerspective(60.0f, 0.1f, 100.0f);
    camera.SetViewport(Extent2D{kViewportW, kViewportH});
    return camera;
}

glm::vec2 ProjectToPixel(const Camera3D& camera, const glm::vec3& world) {
    const glm::vec4 clip = camera.GetViewProjection() * glm::vec4{world, 1.0f};
    return glm::vec2{(clip.x / clip.w * 0.5f + 0.5f) * static_cast<float>(kViewportW),
                     (0.5f - clip.y / clip.w * 0.5f) * static_cast<float>(kViewportH)};
}

// 3D WorldSpace 画布（无旋转、位于原点）UI 点 → 相机像素。
glm::vec2 UiToPixel3D(const Camera3D& camera, const gui::UIRoot& root, const glm::vec2& uiPoint) {
    const float per = root.canvasPerUnit > 0.00001f ? root.canvasPerUnit : 0.01f;
    const glm::vec3 world{(uiPoint.x - root.referenceResolution.x * 0.5f) * per,
                          -(uiPoint.y - root.referenceResolution.y * 0.5f) * per, 0.0f};
    return ProjectToPixel(camera, world);
}

// 2D 平面画布（无旋转、位于原点）UI 点 → Camera2D 屏幕像素。
glm::vec2 UiToPixel2D(const Camera2D& camera, const gui::UIRoot& root, const glm::vec2& uiPoint) {
    const float per = root.worldPerUnit > 0.00001f ? root.worldPerUnit : 0.01f;
    const glm::vec2 world = root.worldOrigin + (uiPoint - root.worldPivot) * per;
    return camera.WorldToScreen(world);
}

void TestCamera3DRay(TestContext& t) {
    const Extent2D vp{kViewportW, kViewportH};
    const Camera3D camera = MakeTestCamera();
    glm::vec3 origin{};
    glm::vec3 dir{};
    UI_CHECK(t, camera.ScreenPointToRay(glm::vec2{400.0f, 300.0f}, vp, origin, dir));
    UI_CHECK(t, glm::length(dir - glm::vec3{0.0f, 0.0f, -1.0f}) < 1.0e-4f);
    UI_CHECK(t, std::abs(origin.x) < 1.0e-4f);
    UI_CHECK(t, std::abs(origin.y) < 1.0e-4f);
    UI_CHECK(t, std::abs(origin.z - 4.9f) < 1.0e-3f);

    const glm::vec2 pixels[3] = {glm::vec2{0.0f, 0.0f}, glm::vec2{800.0f, 600.0f},
                                  glm::vec2{123.0f, 456.0f}};
    for (const glm::vec2& pixel : pixels) {
        glm::vec3 gotOrigin{};
        glm::vec3 gotDir{};
        UI_CHECK(t, camera.ScreenPointToRay(pixel, vp, gotOrigin, gotDir));
        const float ndcX = (pixel.x / static_cast<float>(vp.width)) * 2.0f - 1.0f;
        const float ndcY = 1.0f - (pixel.y / static_cast<float>(vp.height)) * 2.0f;
        const glm::mat4 invVp = camera.GetInverseViewProjection();
        glm::vec4 nearP = invVp * glm::vec4{ndcX, ndcY, -1.0f, 1.0f};
        glm::vec4 farP = invVp * glm::vec4{ndcX, ndcY, 1.0f, 1.0f};
        nearP /= nearP.w;
        farP /= farP.w;
        const glm::vec3 expOrigin{nearP.x, nearP.y, nearP.z};
        const glm::vec3 expDir = glm::normalize(glm::vec3{farP.x - nearP.x, farP.y - nearP.y,
                                                          farP.z - nearP.z});
        UI_CHECK(t, glm::length(gotOrigin - expOrigin) < 1.0e-4f);
        UI_CHECK(t, glm::length(gotDir - expDir) < 1.0e-4f);

        glm::vec3 fwdOrigin{};
        glm::vec3 fwdDir{};
        UI_CHECK(t, MakeCameraRay(camera, pixel, vp, fwdOrigin, fwdDir));
        UI_CHECK(t, glm::length(fwdOrigin - gotOrigin) < 1.0e-7f);
        UI_CHECK(t, glm::length(fwdDir - gotDir) < 1.0e-7f);
    }

    Camera3D ortho;
    ortho.SetPosition(glm::vec3{1.0f, 2.0f, 10.0f});
    ortho.SetTarget(glm::vec3{1.0f, 2.0f, 0.0f});
    ortho.SetUp(glm::vec3{0.0f, 1.0f, 0.0f});
    ortho.SetOrthographic(4.0f, 1.0f, 50.0f);
    ortho.SetViewport(Extent2D{400, 200});
    glm::vec3 oOrigin{};
    glm::vec3 oDir{};
    UI_CHECK(t, ortho.ScreenPointToRay(glm::vec2{0.0f, 0.0f}, Extent2D{400, 200}, oOrigin, oDir));
    UI_CHECK(t, std::abs(oOrigin.z - 9.0f) < 1.0e-3f);
    UI_CHECK(t, std::abs(oOrigin.x - (-7.0f)) < 1.0e-3f);
    UI_CHECK(t, std::abs(oOrigin.y - 6.0f) < 1.0e-3f);
    UI_CHECK(t, glm::length(oDir - glm::vec3{0.0f, 0.0f, -1.0f}) < 1.0e-4f);

    UI_CHECK(t, !camera.ScreenPointToRay(glm::vec2{1.0f, 1.0f}, Extent2D{0, 600}, origin, dir));
}

struct UiFixture {
    Scene scene{"ui_selftest"};
    Entity* overlayRoot = nullptr;
    Entity* overlayButton = nullptr;
    Entity* worldRoot = nullptr;
    Entity* worldButton = nullptr;
    Entity* worldSlider = nullptr;
    Entity* worldScroll = nullptr;
    int clicks = 0;
    float lastSliderValue = -1.0f;
};

void BuildFixture(UiFixture& f) {
    Entity& overlayCanvas = f.scene.CreateEntity("OverlayCanvas");
    f.overlayRoot = &overlayCanvas;
    overlayCanvas.Add<gui::UIRoot>();
    auto& overlayLayout = overlayCanvas.Add<gui::UILayout>();
    overlayLayout.anchorMin = glm::vec2{0.0f, 0.0f};
    overlayLayout.anchorMax = glm::vec2{1.0f, 1.0f};
    overlayLayout.offset = glm::vec4{0.0f, 0.0f, 0.0f, 0.0f};
    overlayLayout.pivot = glm::vec2{0.5f, 0.5f};

    Entity& overlayButton = f.scene.CreateEntity("OverlayButton");
    f.overlayButton = &overlayButton;
    overlayButton.transform.SetParent(&overlayCanvas.transform);
    auto& overlayButtonLayout = overlayButton.Add<gui::UILayout>();
    overlayButtonLayout.anchorMin = glm::vec2{0.0f, 0.0f};
    overlayButtonLayout.anchorMax = glm::vec2{0.0f, 0.0f};
    overlayButtonLayout.offset = glm::vec4{50.0f, 50.0f, 120.0f, 40.0f};
    overlayButtonLayout.pivot = glm::vec2{0.5f, 0.5f};
    auto& overlayBtn = overlayButton.Add<gui::UIButton>();
    overlayBtn.onClick = [&f]() { ++f.clicks; };

    Entity& worldCanvas = f.scene.CreateEntity("WorldCanvas");
    f.worldRoot = &worldCanvas;
    auto& worldRoot = worldCanvas.Add<gui::UIRoot>();
    worldRoot.referenceResolution = glm::vec2{400.0f, 300.0f};
    worldRoot.renderMode = gui::UIRootRenderMode::WorldSpace;
    worldRoot.worldScale = 0.02f;
    auto& worldLayout = worldCanvas.Add<gui::UILayout>();
    worldLayout.anchorMin = glm::vec2{0.0f, 0.0f};
    worldLayout.anchorMax = glm::vec2{0.0f, 0.0f};
    worldLayout.offset = glm::vec4{0.0f, 0.0f, 400.0f, 300.0f};
    worldLayout.pivot = glm::vec2{0.5f, 0.5f};

    Entity& worldButton = f.scene.CreateEntity("WorldButton");
    f.worldButton = &worldButton;
    worldButton.transform.SetParent(&worldCanvas.transform);
    auto& worldButtonLayout = worldButton.Add<gui::UILayout>();
    worldButtonLayout.anchorMin = glm::vec2{0.0f, 0.0f};
    worldButtonLayout.anchorMax = glm::vec2{0.0f, 0.0f};
    worldButtonLayout.offset = glm::vec4{0.0f, 0.0f, 400.0f, 300.0f};
    worldButtonLayout.pivot = glm::vec2{0.5f, 0.5f};
    auto& worldBtn = worldButton.Add<gui::UIButton>();
    worldBtn.onClick = [&f]() { ++f.clicks; };

    Entity& worldSlider = f.scene.CreateEntity("WorldSlider");
    f.worldSlider = &worldSlider;
    worldSlider.transform.SetParent(&worldCanvas.transform);
    auto& sliderLayout = worldSlider.Add<gui::UILayout>();
    sliderLayout.anchorMin = glm::vec2{0.0f, 0.0f};
    sliderLayout.anchorMax = glm::vec2{0.0f, 0.0f};
    sliderLayout.offset = glm::vec4{100.0f, 220.0f, 200.0f, 30.0f};
    sliderLayout.pivot = glm::vec2{0.5f, 0.5f};
    auto& slider = worldSlider.Add<gui::UISlider>();
    slider.value = 0.0f;
    slider.onValueChanged = [&f](float value) { f.lastSliderValue = value; };

    Entity& worldScroll = f.scene.CreateEntity("WorldScroll");
    f.worldScroll = &worldScroll;
    worldScroll.transform.SetParent(&worldCanvas.transform);
    auto& scrollLayout = worldScroll.Add<gui::UILayout>();
    scrollLayout.anchorMin = glm::vec2{0.0f, 0.0f};
    scrollLayout.anchorMax = glm::vec2{0.0f, 0.0f};
    scrollLayout.offset = glm::vec4{20.0f, 20.0f, 120.0f, 80.0f};
    scrollLayout.pivot = glm::vec2{0.5f, 0.5f};
    auto& scroll = worldScroll.Add<gui::UIScrollRect>();
    scroll.vertical = true;
    scroll.wheelStep = 48.0f;

    Entity& scrollContent = f.scene.CreateEntity("ScrollContent");
    scrollContent.transform.SetParent(&worldScroll.transform);
    auto& contentLayout = scrollContent.Add<gui::UILayout>();
    contentLayout.anchorMin = glm::vec2{0.0f, 0.0f};
    contentLayout.anchorMax = glm::vec2{0.0f, 0.0f};
    contentLayout.offset = glm::vec4{0.0f, 0.0f, 100.0f, 300.0f};
    contentLayout.pivot = glm::vec2{0.5f, 0.5f};
}

void TestUnifiedHitsAndOverlayPriority(TestContext& t) {
    UiFixture f;
    BuildFixture(f);
    const Camera3D camera = MakeTestCamera();
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(Extent2D{kViewportW, kViewportH});
    gui::UISystem::SetWorldPointerSource(gui::UiWorldPointerSource{&camera, nullptr});

    const auto* worldRoot = f.worldRoot->Get<gui::UIRoot>();
    UI_CHECK(t, worldRoot != nullptr);
    if (worldRoot == nullptr) {
        return;
    }
    gui::UpdateLayout(f.scene);

    // 先求世界画布中心像素，再验证统一命中：Overlay 链在前，世界链在后。
    const glm::vec2 worldCenterPx = UiToPixel3D(camera, *worldRoot, glm::vec2{200.0f, 150.0f});
    UI_CHECK(t, std::abs(worldCenterPx.x - 400.0f) < 1.0e-2f);
    UI_CHECK(t, std::abs(worldCenterPx.y - 300.0f) < 1.0e-2f);

    gui::UiWorldPointerSource source{&camera, nullptr};
    std::vector<gui::UiHit> hits;
    const gui::UiTree treeDummy{};
    (void)treeDummy;
    gui::UiTree tree;
    tree.Rebuild(f.scene);
    gui::UpdateLayout(f.scene, tree);
    const glm::vec2 overlayPx{100.0f, 70.0f};
    gui::CollectUIHitsUnified(tree, overlayPx, source, hits);
    UI_CHECK(t, hits.size() >= 2);
    bool overlayFirst = !hits.empty() && hits[0].entity == f.overlayButton->id;
    bool worldAfterOverlay = false;
    for (std::size_t i = 0; i < hits.size(); ++i) {
        if (hits[i].entity == f.worldButton->id) {
            worldAfterOverlay = i > 0 && hits[i].canvasRoot == f.worldRoot->id;
            break;
        }
    }
    UI_CHECK(t, overlayFirst);
    UI_CHECK(t, worldAfterOverlay);

    gui::CollectUIHitsUnified(tree, worldCenterPx, source, hits);
    UI_CHECK(t, !hits.empty());
    if (!hits.empty()) {
        UI_CHECK(t, hits[0].entity == f.worldButton->id);
        UI_CHECK(t, std::abs(hits[0].uiPoint.x - 200.0f) < 0.05f);
        UI_CHECK(t, std::abs(hits[0].uiPoint.y - 150.0f) < 0.05f);
    }

    // 无相机来源时仅 Overlay 可命中（旧行为），世界画布射线不参与。
    gui::CollectUIHitsUnified(tree, worldCenterPx, gui::UiWorldPointerSource{}, hits);
    UI_CHECK(t, hits.empty());
    gui::CollectUIHitsUnified(tree, overlayPx, gui::UiWorldPointerSource{}, hits);
    UI_CHECK(t, !hits.empty());
    if (!hits.empty()) {
        UI_CHECK(t, hits[0].entity == f.overlayButton->id);
    }
}

void TestWorldPointerInteraction(TestContext& t) {
    UiFixture f;
    BuildFixture(f);
    const Camera3D camera = MakeTestCamera();

    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(Extent2D{kViewportW, kViewportH});
    gui::UISystem::SetWorldPointerSource(gui::UiWorldPointerSource{&camera, nullptr});

    gui::UpdateLayout(f.scene);
    auto* worldRoot = f.worldRoot->Get<gui::UIRoot>();
    auto* scroll = f.worldScroll->Get<gui::UIScrollRect>();
    auto* slider = f.worldSlider->Get<gui::UISlider>();
    UI_CHECK(t, worldRoot != nullptr && scroll != nullptr && slider != nullptr);
    if (worldRoot == nullptr || scroll == nullptr || slider == nullptr) {
        return;
    }

    // 按钮 hover / press / release 点击。
    const glm::vec2 btnPx = UiToPixel3D(camera, *worldRoot, glm::vec2{200.0f, 150.0f});
    {
        MouseMovedEvent move(btnPx.x, btnPx.y);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, move, &btnPx));
        UI_CHECK(t, gui::UISystem::IsPointerOverUI());
        UI_CHECK(t, gui::UISystem::HoveredEntity() == f.worldButton->id);
        UI_CHECK(t, gui::UISystem::HitChain().size() >= 1);
    }
    {
        MouseButtonPressedEvent press(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, press, &btnPx));
        UI_CHECK(t, gui::UISystem::HasPointerCapture());
        UI_CHECK(t, gui::UISystem::PressedEntity() == f.worldButton->id);
    }
    {
        MouseButtonReleasedEvent release(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, release, &btnPx));
        UI_CHECK(t, !gui::UISystem::HasPointerCapture());
        UI_CHECK(t, f.clicks == 1);
    }

    // 滑条：按在 10% 位置拖动到 60% 位置（世界 UI 局部坐标换算）。
    const glm::vec2 sliderStartPx = UiToPixel3D(camera, *worldRoot, glm::vec2{120.0f, 235.0f});
    const glm::vec2 sliderEndPx = UiToPixel3D(camera, *worldRoot, glm::vec2{220.0f, 235.0f});
    {
        MouseMovedEvent move(sliderStartPx.x, sliderStartPx.y);
        gui::UISystem::HandleEvent(f.scene, move, &sliderStartPx);
        MouseButtonPressedEvent press(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, press, &sliderStartPx));
        UI_CHECK(t, std::abs(slider->value - 0.1f) < 0.02f);
        MouseMovedEvent dragMove(sliderEndPx.x, sliderEndPx.y);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, dragMove, &sliderEndPx));
        UI_CHECK(t, std::abs(slider->value - 0.6f) < 0.02f);
        UI_CHECK(t, std::abs(f.lastSliderValue - slider->value) < 1.0e-6f);
        MouseButtonReleasedEvent release(MouseButton::Left);
        gui::UISystem::HandleEvent(f.scene, release, &sliderEndPx);
    }

    // 滚动区滚轮。
    const glm::vec2 scrollPx = UiToPixel3D(camera, *worldRoot, glm::vec2{50.0f, 50.0f});
    {
        MouseMovedEvent move(scrollPx.x, scrollPx.y);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, move, &scrollPx));
        MouseScrolledEvent wheel(0.0f, -1.0f);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, wheel, &scrollPx));
        UI_CHECK(t, scroll->scrollOffset.y < -1.0f);
    }

    // Reset 清空世界指针来源：随后世界画布不可命中。
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(Extent2D{kViewportW, kViewportH});
    {
        MouseMovedEvent move(btnPx.x, btnPx.y);
        UI_CHECK(t, !gui::UISystem::HandleEvent(f.scene, move, &btnPx));
        UI_CHECK(t, !gui::UISystem::IsPointerOverUI());
    }

    // 2D 平面 WorldSpace 指针交互（Camera2D 来源）。
    Camera2D camera2d;
    camera2d.SetViewport(Extent2D{kViewportW, kViewportH});
    camera2d.SetZoom(1.0f);
    camera2d.SetPosition(glm::vec2{0.0f, 0.0f});
    gui::UpdateLayout(f.scene);
    gui::UISystem::SetWorldPointerSource(gui::UiWorldPointerSource{nullptr, &camera2d});
    const glm::vec2 btn2dPx = UiToPixel2D(camera2d, *worldRoot, glm::vec2{200.0f, 150.0f});
    {
        MouseMovedEvent move(btn2dPx.x, btn2dPx.y);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, move, &btn2dPx));
        UI_CHECK(t, gui::UISystem::HoveredEntity() == f.worldButton->id);
        MouseButtonPressedEvent press(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, press, &btn2dPx));
        MouseButtonReleasedEvent release(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(f.scene, release, &btn2dPx));
        UI_CHECK(t, f.clicks == 2);
    }

    // 2D 平面滑条拖动（验证局部坐标与平面逆变换一致）。
    const glm::vec2 s2dStart = UiToPixel2D(camera2d, *worldRoot, glm::vec2{120.0f, 235.0f});
    const glm::vec2 s2dEnd = UiToPixel2D(camera2d, *worldRoot, glm::vec2{220.0f, 235.0f});
    {
        slider->value = 0.0f;
        MouseMovedEvent move(s2dStart.x, s2dStart.y);
        gui::UISystem::HandleEvent(f.scene, move, &s2dStart);
        MouseButtonPressedEvent press(MouseButton::Left);
        gui::UISystem::HandleEvent(f.scene, press, &s2dStart);
        UI_CHECK(t, std::abs(slider->value - 0.1f) < 0.02f);
        MouseMovedEvent dragMove(s2dEnd.x, s2dEnd.y);
        gui::UISystem::HandleEvent(f.scene, dragMove, &s2dEnd);
        UI_CHECK(t, std::abs(slider->value - 0.6f) < 0.02f);
        MouseButtonReleasedEvent release(MouseButton::Left);
        gui::UISystem::HandleEvent(f.scene, release, &s2dEnd);
    }

    gui::UISystem::Reset();
}

void TestParallelAndBehindMiss(TestContext& t) {
    UiFixture f;
    BuildFixture(f);
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(Extent2D{kViewportW, kViewportH});
    gui::UpdateLayout(f.scene);
    auto* worldRoot = f.worldRoot->Get<gui::UIRoot>();
    const Camera3D camera = MakeTestCamera();
    UI_CHECK(t, worldRoot != nullptr);
    if (worldRoot == nullptr) {
        return;
    }
    const glm::vec2 centerPx = UiToPixel3D(camera, *worldRoot, glm::vec2{200.0f, 150.0f});
    const gui::UiWorldPointerSource source{&camera, nullptr};
    gui::UiTree tree;

    // 射线与画布平行（画布绕 Y 转 90°，法线为 ±X，视线沿 -Z）。
    f.worldRoot->transform.SetLocalEuler(glm::vec3{0.0f, glm::radians(90.0f), 0.0f});
    gui::UpdateLayout(f.scene, tree);
    std::vector<gui::UiHit> hits;
    gui::CollectUIHitsUnified(tree, centerPx, source, hits);
    UI_CHECK(t, hits.empty());

    // 画布在射线后方：相机看向 +Z，画布仍在 z=0 原点平面。
    f.worldRoot->transform.SetLocalEuler(glm::vec3{0.0f, 0.0f, 0.0f});
    Camera3D away;
    away.SetPosition(glm::vec3{0.0f, 0.0f, 5.0f});
    away.SetTarget(glm::vec3{0.0f, 0.0f, 10.0f});
    away.SetUp(glm::vec3{0.0f, 1.0f, 0.0f});
    away.SetPerspective(60.0f, 0.1f, 100.0f);
    away.SetViewport(Extent2D{kViewportW, kViewportH});
    gui::UpdateLayout(f.scene, tree);
    gui::CollectUIHitsUnified(tree, glm::vec2{400.0f, 300.0f},
                              gui::UiWorldPointerSource{&away, nullptr}, hits);
    UI_CHECK(t, hits.empty());
}

void TestDeterministicSave(TestContext& t) {
    UiFixture f;
    BuildFixture(f);
    Scene reloaded;
    const std::string saved1 = SceneSerializer::SaveToString(f.scene);
    const std::string saved2 = SceneSerializer::SaveToString(f.scene);
    UI_CHECK(t, !saved1.empty());
    UI_CHECK(t, saved1 == saved2);
    std::string error;
    UI_CHECK(t, SceneSerializer::LoadFromString(reloaded, saved1, &error));
    UI_CHECK(t, error.empty());
    UI_CHECK(t, reloaded.EntityCount() == f.scene.EntityCount());
    const std::string saved3 = SceneSerializer::SaveToString(reloaded);
    UI_CHECK(t, saved1 == saved3);
}

// P3-E2：画布创建摆位/朝向（2D rot=0、3D 正对相机）与默认 worldScale。
void TestCanvasCreationPlacementE2(TestContext& t) {
    Scene scene{"ui_selftest_e2"};
    EditorSceneViewInfo view2d;
    view2d.valid = true;
    view2d.view3D = false;
    view2d.center = glm::vec3{12.0f, -7.0f, 0.0f};

    Entity& canvas2d = CreateCanvasEntity(scene, true, view2d);
    auto* root2d = canvas2d.Get<gui::UIRoot>();
    UI_CHECK(t, root2d != nullptr);
    if (root2d != nullptr) {
        UI_CHECK(t, root2d->renderMode == gui::UIRootRenderMode::WorldSpace);
        UI_CHECK(t, root2d->worldScale == gui::UIRoot{}.worldScale);
    }
    UI_CHECK(t, glm::length(canvas2d.transform.GetLocalPosition() - glm::vec3{12.0f, -7.0f, 0.0f}) <
                    1.0e-5f);
    UI_CHECK(t, std::abs(canvas2d.transform.GetLocalEuler().x) < 1.0e-6f);
    UI_CHECK(t, std::abs(canvas2d.transform.GetLocalEuler().y) < 1.0e-6f);
    UI_CHECK(t, std::abs(canvas2d.transform.GetLocalEuler().z) < 1.0e-6f);

    Entity& overlay = CreateCanvasEntity(scene, false, view2d);
    auto* overlayRoot = overlay.Get<gui::UIRoot>();
    UI_CHECK(t, overlayRoot != nullptr &&
                    overlayRoot->renderMode == gui::UIRootRenderMode::Overlay);
    UI_CHECK(t, glm::length(overlay.transform.GetLocalPosition()) < 1.0e-6f);

    // 3D 视图：画布 +Z 法线朝相机，X/Y 轴 1:1 对齐相机 right/up。
    Camera3D camera;
    camera.SetPosition(glm::vec3{2.0f, 3.0f, 7.0f});
    camera.SetTarget(glm::vec3{0.0f, 0.5f, 0.0f});
    camera.SetUp(glm::vec3{0.0f, 1.0f, 0.0f});
    camera.SetPerspective(60.0f, 0.1f, 100.0f);
    camera.SetViewport(Extent2D{kViewportW, kViewportH});
    const glm::mat4 view = camera.GetView();
    EditorSceneViewInfo view3d;
    view3d.valid = true;
    view3d.view3D = true;
    view3d.center = glm::vec3{0.0f, 0.5f, 0.0f};
    view3d.right = glm::vec3{view[0][0], view[1][0], view[2][0]};
    view3d.up = glm::vec3{view[0][1], view[1][1], view[2][1]};
    view3d.normal = glm::vec3{view[0][2], view[1][2], view[2][2]};

    Entity& canvas3d = CreateCanvasEntity(scene, true, view3d);
    UI_CHECK(t, glm::length(canvas3d.transform.GetLocalPosition() - view3d.center) < 1.0e-5f);
    const glm::mat4 world = canvas3d.transform.WorldMatrix();
    const glm::vec3 axisX = glm::normalize(glm::vec3{world[0][0], world[0][1], world[0][2]});
    const glm::vec3 axisY = glm::normalize(glm::vec3{world[1][0], world[1][1], world[1][2]});
    const glm::vec3 axisZ = glm::normalize(glm::vec3{world[2][0], world[2][1], world[2][2]});
    UI_CHECK(t, glm::dot(axisZ, glm::normalize(view3d.normal)) > 0.9999f);
    UI_CHECK(t, glm::dot(axisX, glm::normalize(view3d.right)) > 0.9999f);
    UI_CHECK(t, glm::dot(axisY, glm::normalize(view3d.up)) > 0.9999f);

    // 正对相机的画布中心经相机投影落在画面中心。
    const glm::vec4 clip = camera.GetViewProjection() * glm::vec4{view3d.center, 1.0f};
    UI_CHECK(t, clip.w > 0.0f);
    if (clip.w > 0.0f) {
        UI_CHECK(t, std::abs(clip.x / clip.w) < 1.0e-4f);
        UI_CHECK(t, std::abs(clip.y / clip.w) < 1.0e-4f);
    }
}

// P3-E2：一条 SceneStructureCommand 撤销整棵画布创建；模式互切走 ComponentFieldCommand 撤销，
// 不归零 Transform，重开场景序列化稳定。
void TestCanvasUndoAndModeSwitchE2(TestContext& t) {
    {
        Scene scene{"ui_selftest_e2_undo"};
        UndoStack undo;
        scene.FlushPendingDestroy();
        const std::string before = SceneSerializer::SaveToString(scene, true);
        EditorSceneViewInfo view;
        view.valid = true;
        view.view3D = false;
        view.center = glm::vec3{1.0f, 2.0f, 0.0f};
        Entity& canvas = CreateCanvasEntity(scene, true, view);
        (void)canvas;
        const std::string after = SceneSerializer::SaveToString(scene, true);
        undo.Push(std::make_unique<SceneStructureCommand>(scene, nullptr, "创建 UI 画布", before,
                                                          after));
        UI_CHECK(t, scene.EntityCount() == 1);
        UI_CHECK(t, undo.UndoDepth() == 1);
        UI_CHECK(t, undo.Undo());
        UI_CHECK(t, scene.EntityCount() == 0);
        UI_CHECK(t, undo.Redo());
        UI_CHECK(t, scene.EntityCount() == 1);
        gs::Entity* reloadedCanvas = nullptr;
        scene.ForEachEntity([&](gs::Entity& entity) {
            if (entity.Has<gui::UIRoot>()) {
                reloadedCanvas = &entity;
            }
        });
        UI_CHECK(t, reloadedCanvas != nullptr);
        if (reloadedCanvas != nullptr) {
            const auto* root = reloadedCanvas->Get<gui::UIRoot>();
            UI_CHECK(t, root != nullptr &&
                            root->renderMode == gui::UIRootRenderMode::WorldSpace);
            UI_CHECK(t, glm::length(reloadedCanvas->transform.GetLocalPosition() -
                                    glm::vec3{1.0f, 2.0f, 0.0f}) < 1.0e-5f);
        }
    }
    {
        Scene scene{"ui_selftest_e2_mode"};
        EditorSceneViewInfo view;
        view.valid = true;
        view.view3D = false;
        view.center = glm::vec3{3.0f, 4.0f, 0.0f};
        Entity& canvas = CreateCanvasEntity(scene, true, view);
        auto* root = canvas.Get<gui::UIRoot>();
        UI_CHECK(t, root != nullptr);
        if (root == nullptr) {
            return;
        }
        nlohmann::json before;
        root->ToJson(before);
        root->renderMode = gui::UIRootRenderMode::Overlay; // 切 Overlay 不归零 Transform
        nlohmann::json after;
        root->ToJson(after);
        UI_CHECK(t, before != after);
        UI_CHECK(t, glm::length(canvas.transform.GetLocalPosition() - glm::vec3{3.0f, 4.0f, 0.0f}) <
                        1.0e-5f);
        UndoStack undo;
        undo.Push(std::make_unique<ComponentFieldCommand>(scene, nullptr, canvas.id, "UIRoot",
                                                          before, after, "修改 UIRoot"));
        undo.Undo();
        UI_CHECK(t, root->renderMode == gui::UIRootRenderMode::WorldSpace);
        undo.Redo();
        UI_CHECK(t, root->renderMode == gui::UIRootRenderMode::Overlay);

        const std::string saved = SceneSerializer::SaveToString(scene);
        UI_CHECK(t, saved == SceneSerializer::SaveToString(scene));
        UI_CHECK(t, saved.find("\"renderMode\": \"overlay\"") != std::string::npos);
        Scene reloaded{"reloaded"};
        std::string error;
        UI_CHECK(t, SceneSerializer::LoadFromString(reloaded, saved, &error));
        UI_CHECK(t, error.empty());
        gs::Entity* found = nullptr;
        reloaded.ForEachEntity([&](gs::Entity& entity) {
            if (entity.Has<gui::UIRoot>()) {
                found = &entity;
            }
        });
        UI_CHECK(t, found != nullptr);
        if (found != nullptr) {
            const auto* rr = found->Get<gui::UIRoot>();
            UI_CHECK(t, rr != nullptr && rr->renderMode == gui::UIRootRenderMode::Overlay);
            UI_CHECK(t, glm::length(found->transform.GetLocalPosition() -
                                    glm::vec3{3.0f, 4.0f, 0.0f}) < 1.0e-5f);
            UI_CHECK(t, saved == SceneSerializer::SaveToString(reloaded));
        }
    }
}

struct TestCameraResolverSlot {
    Scene* scene = nullptr;
};

gui::UiCameraResolveResult TestCameraResolverFn(void* context, EntityId targetCamera,
                                                gui::UiCameraSnapshot& outSnapshot) {
    const auto* slot = static_cast<const TestCameraResolverSlot*>(context);
    if (slot == nullptr || slot->scene == nullptr) {
        return gui::UiCameraResolveResult::Invalid;
    }
    return ResolveUiCameraTarget(*slot->scene, targetCamera, outSnapshot);
}

// 按统一出口 canvasWorld/canvasPerUnit 把 UI 点投影到视口像素。
glm::vec2 ProjectCanvasPoint(const Camera3D& camera, const gui::UIRoot& root,
                             const glm::vec2& uiPoint, int width, int height) {
    const float per = root.canvasPerUnit;
    const glm::vec3 local{(uiPoint.x - root.referenceResolution.x * 0.5f) * per,
                          -(uiPoint.y - root.referenceResolution.y * 0.5f) * per, 0.0f};
    const glm::vec4 clip =
        camera.GetViewProjection() * (root.canvasWorld * glm::vec4{local, 1.0f});
    return glm::vec2{(clip.x / clip.w * 0.5f + 0.5f) * static_cast<float>(width),
                     (0.5f - clip.y / clip.w * 0.5f) * static_cast<float>(height)};
}

const nlohmann::json* FindRootComponentJson(const nlohmann::json& doc) {
    if (!doc.is_object()) {
        return nullptr;
    }
    const auto entitiesIt = doc.find("entities");
    if (entitiesIt == doc.end() || !entitiesIt->is_array()) {
        return nullptr;
    }
    for (const auto& entity : *entitiesIt) {
        const auto compIt = entity.find("components");
        if (compIt == entity.end() || !compIt->is_array()) {
            continue;
        }
        for (const auto& comp : *compIt) {
            if (comp.value("type", std::string{}) == "UIRoot") {
                return &comp;
            }
        }
    }
    return nullptr;
}

// E3：ScreenSpaceCamera 序列化（实体引用序号、前向引用、旧模式输出不变、无 codec 快照、钳制）。
void TestSsCameraSerializationE3(TestContext& t) {
    Scene scene{"sscam_ser"};
    Entity& camEntity = scene.CreateEntity("MainCam");
    camEntity.Add<Camera>();
    camEntity.transform.SetLocalPosition({0.0f, 0.0f, 10.0f});
    Entity& canvas = scene.CreateEntity("SSCanvas");
    auto& root = canvas.Add<gui::UIRoot>();
    root.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    root.targetCamera = camEntity.id;
    root.planeDistance = 7.5f;
    root.referenceResolution = {1280.0f, 720.0f};

    const std::string saved = SceneSerializer::SaveToString(scene);
    UI_CHECK(t, saved == SceneSerializer::SaveToString(scene));
    const nlohmann::json doc = nlohmann::json::parse(saved, nullptr, false);
    UI_CHECK(t, !doc.is_discarded());
    const nlohmann::json* rootJson = FindRootComponentJson(doc);
    UI_CHECK(t, rootJson != nullptr);
    if (rootJson != nullptr) {
        UI_CHECK(t, rootJson->value("renderMode", std::string{}) == "screenSpaceCamera");
        UI_CHECK(t, rootJson->find("targetCamera") != rootJson->end());
        UI_CHECK(t, rootJson->find("planeDistance") != rootJson->end());
        if (rootJson->find("targetCamera") != rootJson->end()) {
            UI_CHECK(t, (*rootJson)["targetCamera"].get<u64>() == 1u);
        }
        if (rootJson->find("planeDistance") != rootJson->end()) {
            UI_CHECK(t, std::abs((*rootJson)["planeDistance"].get<float>() - 7.5f) < 1.0e-5f);
        }
    }

    Scene reloaded{"sscam_reload"};
    std::string error;
    UI_CHECK(t, SceneSerializer::LoadFromString(reloaded, saved, &error));
    UI_CHECK(t, error.empty());
    Entity* loadedCanvas = nullptr;
    Entity* loadedCam = nullptr;
    reloaded.ForEachEntity([&](Entity& entity) {
        if (entity.Has<gui::UIRoot>()) {
            loadedCanvas = &entity;
        }
        if (entity.Has<Camera>()) {
            loadedCam = &entity;
        }
    });
    UI_CHECK(t, loadedCanvas != nullptr && loadedCam != nullptr);
    if (loadedCanvas != nullptr && loadedCam != nullptr) {
        const auto* loadedRoot = loadedCanvas->Get<gui::UIRoot>();
        UI_CHECK(t, loadedRoot != nullptr);
        if (loadedRoot != nullptr) {
            UI_CHECK(t, loadedRoot->renderMode == gui::UIRootRenderMode::ScreenSpaceCamera);
            UI_CHECK(t, loadedRoot->targetCamera == loadedCam->id);
            UI_CHECK(t, std::abs(loadedRoot->planeDistance - 7.5f) < 1.0e-5f);
        }
        UI_CHECK(t, saved == SceneSerializer::SaveToString(reloaded));
    }

    // 前向引用：画布实体在数组里先于目标相机（序号 2），依赖三遍加载解析。
    Scene forward{"sscam_forward"};
    Entity& firstCanvas = forward.CreateEntity("CanvasFirst");
    auto& firstRoot = firstCanvas.Add<gui::UIRoot>();
    firstRoot.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    Entity& secondCam = forward.CreateEntity("CameraSecond");
    secondCam.Add<Camera>();
    firstRoot.targetCamera = secondCam.id;
    const std::string forwardSaved = SceneSerializer::SaveToString(forward);
    const nlohmann::json forwardDoc = nlohmann::json::parse(forwardSaved, nullptr, false);
    const nlohmann::json* forwardRootJson = FindRootComponentJson(forwardDoc);
    UI_CHECK(t, forwardRootJson != nullptr);
    if (forwardRootJson != nullptr && forwardRootJson->find("targetCamera") != forwardRootJson->end()) {
        UI_CHECK(t, (*forwardRootJson)["targetCamera"].get<u64>() == 2u);
    }
    Scene forwardLoaded{"sscam_forward_loaded"};
    error.clear();
    UI_CHECK(t, SceneSerializer::LoadFromString(forwardLoaded, forwardSaved, &error));
    UI_CHECK(t, error.empty());
    Entity* forwardCanvasEntity = nullptr;
    Entity* forwardCameraEntity = nullptr;
    forwardLoaded.ForEachEntity([&](Entity& entity) {
        if (entity.Has<gui::UIRoot>()) {
            forwardCanvasEntity = &entity;
        }
        if (entity.Has<Camera>()) {
            forwardCameraEntity = &entity;
        }
    });
    UI_CHECK(t, forwardCanvasEntity != nullptr && forwardCameraEntity != nullptr);
    if (forwardCanvasEntity != nullptr && forwardCameraEntity != nullptr) {
        const auto* fr = forwardCanvasEntity->Get<gui::UIRoot>();
        UI_CHECK(t, fr != nullptr && fr->targetCamera == forwardCameraEntity->id);
        UI_CHECK(t, std::abs((fr != nullptr ? fr->planeDistance : 0.0f) - 5.0f) < 1.0e-5f);
        UI_CHECK(t, forwardSaved == SceneSerializer::SaveToString(forwardLoaded));
    }

    // 旧模式输出不变：不写 targetCamera / planeDistance。
    gui::UIRoot overlayRoot;
    nlohmann::json overlayJson;
    overlayRoot.ToJson(overlayJson);
    UI_CHECK(t, overlayJson.find("targetCamera") == overlayJson.end());
    UI_CHECK(t, overlayJson.find("planeDistance") == overlayJson.end());
    gui::UIRoot worldRoot;
    worldRoot.renderMode = gui::UIRootRenderMode::WorldSpace;
    worldRoot.worldScale = 0.02f;
    nlohmann::json worldJson;
    worldRoot.ToJson(worldJson);
    UI_CHECK(t, worldJson.find("targetCamera") == worldJson.end());
    UI_CHECK(t, worldJson.find("planeDistance") == worldJson.end());

    // 无 codec（组件字段撤销快照）：读写原始句柄可无损往返。
    Scene rawScene{"sscam_raw"};
    Entity& rawCam = rawScene.CreateEntity("RawCam");
    gui::UIRoot rawRoot;
    rawRoot.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    rawRoot.targetCamera = rawCam.id;
    rawRoot.planeDistance = 3.5f;
    nlohmann::json rawSnapshot;
    rawRoot.ToJson(rawSnapshot);
    UI_CHECK(t, rawSnapshot.find("targetCamera") != rawSnapshot.end());
    UI_CHECK(t, rawSnapshot.find("planeDistance") != rawSnapshot.end());
    gui::UIRoot restoredRoot;
    UI_CHECK(t, restoredRoot.FromJson(rawSnapshot));
    UI_CHECK(t, restoredRoot.renderMode == gui::UIRootRenderMode::ScreenSpaceCamera);
    UI_CHECK(t, restoredRoot.targetCamera == rawCam.id);
    UI_CHECK(t, std::abs(restoredRoot.planeDistance - 3.5f) < 1.0e-6f);

    // 缺省与钳制：planeDistance 缺失/非法回落 5.0，targetCamera 缺省为空。
    const nlohmann::json badDistance =
        nlohmann::json::parse(R"({"renderMode":"screenSpaceCamera","planeDistance":-3.0})");
    gui::UIRoot clamped;
    clamped.planeDistance = 9.0f;
    UI_CHECK(t, clamped.FromJson(badDistance));
    UI_CHECK(t, std::abs(clamped.planeDistance - 5.0f) < 1.0e-6f);
    UI_CHECK(t, clamped.targetCamera.IsNull());
    const nlohmann::json missingFields =
        nlohmann::json::parse(R"({"renderMode":"screenSpaceCamera","targetCamera":0})");
    clamped.planeDistance = 9.0f;
    UI_CHECK(t, clamped.FromJson(missingFields));
    UI_CHECK(t, std::abs(clamped.planeDistance - 5.0f) < 1.0e-6f);
    UI_CHECK(t, clamped.targetCamera.IsNull());

    // 宿主解析规则：自动活动相机 / 悬挂回落 / 显式非相机或禁用不回落 / 无相机。
    Scene resolveScene{"sscam_resolve"};
    Entity& camA = resolveScene.CreateEntity("CamA");
    auto& camAComp = camA.Add<Camera>();
    camAComp.fovY = 50.0f;
    camA.transform.SetLocalPosition({1.0f, 2.0f, 10.0f});
    Entity& camB = resolveScene.CreateEntity("CamB");
    auto& camBComp = camB.Add<Camera>();
    camBComp.fovY = 70.0f;
    camBComp.priority = 5;
    camB.transform.SetLocalPosition({5.0f, 0.0f, 8.0f});
    resolveScene.RefreshTransforms();
    const EntityId deletedCamId = camA.id;
    resolveScene.DestroyEntity(camA.id);
    resolveScene.FlushPendingDestroy();
    UI_CHECK(t, resolveScene.Find(deletedCamId) == nullptr);
    gui::UiCameraSnapshot snapshot;
    UI_CHECK(t, ResolveUiCameraTarget(resolveScene, deletedCamId, snapshot) ==
                    gui::UiCameraResolveResult::FallbackToActive);
    UI_CHECK(t, glm::length(snapshot.camera.Position() - glm::vec3{5.0f, 0.0f, 8.0f}) < 1.0e-3f);
    UI_CHECK(t, ResolveUiCameraTarget(resolveScene, EntityId{}, snapshot) ==
                    gui::UiCameraResolveResult::Ok);
    UI_CHECK(t, glm::length(snapshot.camera.Position() - glm::vec3{5.0f, 0.0f, 8.0f}) < 1.0e-3f);
    Entity& plain = resolveScene.CreateEntity("Plain");
    UI_CHECK(t, ResolveUiCameraTarget(resolveScene, plain.id, snapshot) ==
                    gui::UiCameraResolveResult::Invalid);
    Entity& offCam = resolveScene.CreateEntity("OffCam");
    offCam.Add<Camera>();
    offCam.active = false;
    UI_CHECK(t, ResolveUiCameraTarget(resolveScene, offCam.id, snapshot) ==
                    gui::UiCameraResolveResult::Invalid);
    Scene emptyScene{"sscam_empty"};
    UI_CHECK(t, ResolveUiCameraTarget(emptyScene, EntityId{}, snapshot) ==
                    gui::UiCameraResolveResult::Invalid);
    UI_CHECK(t, ResolveUiCameraTarget(emptyScene, EntityId{42u, 1u}, snapshot) ==
                    gui::UiCameraResolveResult::Invalid);
}

// E3：ScreenSpaceCamera 视锥解算（透视/正交、相机移动后屏幕大小恒定、画布 Transform 语义、WorldSpace 对照、无效目标不绘制）。
void TestSsCameraViewportScaleE3(TestContext& t) {
    constexpr int kWidth = 1280;
    constexpr int kHeight = 720;
    const Extent2D vp{kWidth, kHeight};
    const float expectedPer = 2.0f * 5.0f * std::tan(glm::radians(30.0f)) / 720.0f;

    Scene scene{"sscam_scale"};
    Entity& cameraEntity = scene.CreateEntity("MainCamera");
    auto& cameraComp = cameraEntity.Add<Camera>();
    cameraComp.fovY = 60.0f;
    cameraComp.nearPlane = 0.1f;
    cameraComp.farPlane = 100.0f;
    cameraEntity.transform.SetLocalPosition({0.0f, 0.0f, 10.0f});
    Entity& canvasEntity = scene.CreateEntity("SSCanvas");
    auto& root = canvasEntity.Add<gui::UIRoot>();
    root.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    root.referenceResolution = {1280.0f, 720.0f};
    root.planeDistance = 5.0f;
    Entity& worldCanvasEntity = scene.CreateEntity("WorldCanvas");
    auto& worldRoot = worldCanvasEntity.Add<gui::UIRoot>();
    worldRoot.renderMode = gui::UIRootRenderMode::WorldSpace;
    worldRoot.referenceResolution = {1280.0f, 720.0f};
    worldRoot.worldScale = 0.01f;
    Entity& plainEntity = scene.CreateEntity("Plain");
    Entity& badCanvasEntity = scene.CreateEntity("BadCanvas");
    auto& badRoot = badCanvasEntity.Add<gui::UIRoot>();
    badRoot.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    badRoot.targetCamera = plainEntity.id;
    scene.RefreshTransforms();

    TestCameraResolverSlot slot{&scene};
    gui::UiCameraResolver resolver;
    resolver.context = &slot;
    resolver.resolve = &TestCameraResolverFn;
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(vp);
    gui::SetUiCameraResolver(resolver);

    gui::UpdateLayout(scene);
    UI_CHECK(t, root.canvasWorldValid);
    UI_CHECK(t, !root.worldPlaneValid);
    UI_CHECK(t, !badRoot.canvasWorldValid);
    UI_CHECK(t, std::abs(root.canvasPerUnit - expectedPer) < 1.0e-6f);
    glm::vec3 center = glm::vec3(root.canvasWorld * glm::vec4{0.0f, 0.0f, 0.0f, 1.0f});
    UI_CHECK(t, glm::length(center - glm::vec3{0.0f, 0.0f, 5.0f}) < 1.0e-4f);

    const glm::vec2 uiCorners[4] = {{0.0f, 0.0f},
                                    {static_cast<float>(kWidth), 0.0f},
                                    {0.0f, static_cast<float>(kHeight)},
                                    {static_cast<float>(kWidth), static_cast<float>(kHeight)}};
    const glm::vec2 pxCorners[4] = {{0.0f, 0.0f},
                                    {static_cast<float>(kWidth), 0.0f},
                                    {0.0f, static_cast<float>(kHeight)},
                                    {static_cast<float>(kWidth), static_cast<float>(kHeight)}};
    gui::UiCameraSnapshot snapshot;
    UI_CHECK(t, ResolveUiCameraTarget(scene, root.targetCamera, snapshot) ==
                    gui::UiCameraResolveResult::Ok);
    snapshot.camera.SetViewport(vp);
    for (int i = 0; i < 4; ++i) {
        const glm::vec2 px = ProjectCanvasPoint(snapshot.camera, root, uiCorners[i], kWidth, kHeight);
        UI_CHECK(t, glm::length(px - pxCorners[i]) < 0.5f);
    }
    const float ssWidthBefore =
        std::abs(ProjectCanvasPoint(snapshot.camera, root, glm::vec2{static_cast<float>(kWidth), 360.0f},
                                    kWidth, kHeight).x -
                 ProjectCanvasPoint(snapshot.camera, root, glm::vec2{0.0f, 360.0f}, kWidth, kHeight).x);
    const float wsWidthBefore =
        std::abs(ProjectCanvasPoint(snapshot.camera, worldRoot, glm::vec2{static_cast<float>(kWidth), 360.0f},
                                    kWidth, kHeight).x -
                 ProjectCanvasPoint(snapshot.camera, worldRoot, glm::vec2{0.0f, 360.0f}, kWidth, kHeight).x);
    UI_CHECK(t, std::abs(ssWidthBefore - static_cast<float>(kWidth)) < 0.5f);

    // 相机拉远一倍：SS 画布中心随相机后退、屏幕宽度不变；WorldSpace 画布屏幕宽度明显缩小。
    cameraEntity.transform.SetLocalPosition({0.0f, 0.0f, 20.0f});
    scene.RefreshTransforms();
    gui::UpdateLayout(scene);
    UI_CHECK(t, root.canvasWorldValid);
    UI_CHECK(t, std::abs(root.canvasPerUnit - expectedPer) < 1.0e-6f);
    center = glm::vec3(root.canvasWorld * glm::vec4{0.0f, 0.0f, 0.0f, 1.0f});
    UI_CHECK(t, glm::length(center - glm::vec3{0.0f, 0.0f, 15.0f}) < 1.0e-3f);
    snapshot = gui::UiCameraSnapshot{};
    UI_CHECK(t, ResolveUiCameraTarget(scene, root.targetCamera, snapshot) ==
                    gui::UiCameraResolveResult::Ok);
    snapshot.camera.SetViewport(vp);
    for (int i = 0; i < 4; ++i) {
        const glm::vec2 px = ProjectCanvasPoint(snapshot.camera, root, uiCorners[i], kWidth, kHeight);
        UI_CHECK(t, glm::length(px - pxCorners[i]) < 0.5f);
    }
    const float ssWidthAfter =
        std::abs(ProjectCanvasPoint(snapshot.camera, root, glm::vec2{static_cast<float>(kWidth), 360.0f},
                                    kWidth, kHeight).x -
                 ProjectCanvasPoint(snapshot.camera, root, glm::vec2{0.0f, 360.0f}, kWidth, kHeight).x);
    const float wsWidthAfter =
        std::abs(ProjectCanvasPoint(snapshot.camera, worldRoot, glm::vec2{static_cast<float>(kWidth), 360.0f},
                                    kWidth, kHeight).x -
                 ProjectCanvasPoint(snapshot.camera, worldRoot, glm::vec2{0.0f, 360.0f}, kWidth, kHeight).x);
    UI_CHECK(t, std::abs(ssWidthAfter - ssWidthBefore) < 0.5f);
    UI_CHECK(t, wsWidthAfter < wsWidthBefore * 0.6f);

    // 画布实体自身位置/旋转不参与；世界缩放作为 UI 内容密度缩放（2×）。
    canvasEntity.transform.SetLocalPosition({100.0f, -50.0f, 3.0f});
    canvasEntity.transform.SetLocalEuler({0.2f, 0.3f, 0.4f});
    canvasEntity.transform.SetLocalScale({2.0f, 2.0f, 1.0f});
    scene.RefreshTransforms();
    gui::UpdateLayout(scene);
    UI_CHECK(t, root.canvasWorldValid);
    UI_CHECK(t, std::abs(root.canvasPerUnit - expectedPer) < 1.0e-6f);
    center = glm::vec3(root.canvasWorld * glm::vec4{0.0f, 0.0f, 0.0f, 1.0f});
    UI_CHECK(t, glm::length(center - glm::vec3{0.0f, 0.0f, 15.0f}) < 1.0e-3f);
    const float per = root.canvasPerUnit;
    const glm::vec3 localRight{(static_cast<float>(kWidth) - 640.0f) * per, 0.0f, 0.0f};
    const glm::vec3 worldRight = glm::vec3(root.canvasWorld * glm::vec4{localRight, 1.0f});
    UI_CHECK(t, std::abs(glm::length(worldRight - center) - 640.0f * per * 2.0f) < 1.0e-3f);

    // 正交相机：perUnit = 2*orthoSize/refY，四角同样映射到屏幕四角。
    Scene ortho{"sscam_ortho"};
    Entity& orthoCamEntity = ortho.CreateEntity("OrthoCam");
    auto& orthoCam = orthoCamEntity.Add<Camera>();
    orthoCam.projection = Camera::Projection::Orthographic;
    orthoCam.orthoSize = 80.0f;
    orthoCam.nearPlane = 0.1f;
    orthoCam.farPlane = 100.0f;
    orthoCamEntity.transform.SetLocalPosition({0.0f, 0.0f, 10.0f});
    Entity& orthoCanvas = ortho.CreateEntity("OrthoCanvas");
    auto& orthoRoot = orthoCanvas.Add<gui::UIRoot>();
    orthoRoot.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    orthoRoot.referenceResolution = {1280.0f, 720.0f};
    orthoRoot.planeDistance = 4.0f;
    ortho.RefreshTransforms();
    slot.scene = &ortho;
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(vp);
    gui::SetUiCameraResolver(resolver);
    gui::UpdateLayout(ortho);
    const float expectedOrthoPer = 2.0f * 80.0f / 720.0f;
    UI_CHECK(t, orthoRoot.canvasWorldValid);
    UI_CHECK(t, std::abs(orthoRoot.canvasPerUnit - expectedOrthoPer) < 1.0e-6f);
    center = glm::vec3(orthoRoot.canvasWorld * glm::vec4{0.0f, 0.0f, 0.0f, 1.0f});
    UI_CHECK(t, glm::length(center - glm::vec3{0.0f, 0.0f, 6.0f}) < 1.0e-3f);
    gui::UiCameraSnapshot orthoSnapshot;
    UI_CHECK(t, ResolveUiCameraTarget(ortho, orthoRoot.targetCamera, orthoSnapshot) ==
                    gui::UiCameraResolveResult::Ok);
    orthoSnapshot.camera.SetViewport(vp);
    for (int i = 0; i < 4; ++i) {
        const glm::vec2 px =
            ProjectCanvasPoint(orthoSnapshot.camera, orthoRoot, uiCorners[i], kWidth, kHeight);
        UI_CHECK(t, glm::length(px - pxCorners[i]) < 0.5f);
    }

    gui::UISystem::Reset();
}

// E3：ScreenSpaceCamera 画布真 3D 拾取与播放态指针交互（按钮/滑条；相机移动后仍一致）。
void TestSsCameraPointerInteractionE3(TestContext& t) {
    constexpr int kWidth = 800;
    constexpr int kHeight = 600;
    const Extent2D vp{kWidth, kHeight};

    Scene scene{"sscam_pointer"};
    Entity& cameraEntity = scene.CreateEntity("MainCamera");
    cameraEntity.Add<Camera>();
    cameraEntity.transform.SetLocalPosition({0.0f, 0.0f, 10.0f});
    Entity& canvas = scene.CreateEntity("SSCanvas");
    auto& root = canvas.Add<gui::UIRoot>();
    root.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    root.referenceResolution = {800.0f, 600.0f};
    root.planeDistance = 5.0f;
    auto& rootLayout = canvas.Add<gui::UILayout>();
    rootLayout.anchorMin = {0.0f, 0.0f};
    rootLayout.anchorMax = {1.0f, 1.0f};
    rootLayout.offset = {0.0f, 0.0f, 0.0f, 0.0f};
    rootLayout.pivot = {0.5f, 0.5f};

    int clicks = 0;
    float lastSliderValue = -1.0f;
    Entity& button = scene.CreateEntity("Button");
    button.transform.SetParent(&canvas.transform);
    auto& buttonLayout = button.Add<gui::UILayout>();
    buttonLayout.anchorMin = {0.0f, 0.0f};
    buttonLayout.anchorMax = {0.0f, 0.0f};
    buttonLayout.offset = {50.0f, 50.0f, 120.0f, 40.0f};
    buttonLayout.pivot = {0.5f, 0.5f};
    auto& uiButton = button.Add<gui::UIButton>();
    uiButton.onClick = [&clicks]() { ++clicks; };

    Entity& sliderEntity = scene.CreateEntity("Slider");
    sliderEntity.transform.SetParent(&canvas.transform);
    auto& sliderLayout = sliderEntity.Add<gui::UILayout>();
    sliderLayout.anchorMin = {0.0f, 0.0f};
    sliderLayout.anchorMax = {0.0f, 0.0f};
    sliderLayout.offset = {100.0f, 220.0f, 200.0f, 30.0f};
    sliderLayout.pivot = {0.5f, 0.5f};
    auto& slider = sliderEntity.Add<gui::UISlider>();
    slider.value = 0.0f;
    slider.onValueChanged = [&lastSliderValue](float value) { lastSliderValue = value; };
    scene.RefreshTransforms();

    TestCameraResolverSlot slot{&scene};
    gui::UiCameraResolver resolver;
    resolver.context = &slot;
    resolver.resolve = &TestCameraResolverFn;
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(vp);
    gui::SetUiCameraResolver(resolver);

    gui::UiCameraSnapshot snapshot;
    UI_CHECK(t, ResolveUiCameraTarget(scene, EntityId{}, snapshot) ==
                    gui::UiCameraResolveResult::Ok);
    snapshot.camera.SetViewport(vp);
    gui::UISystem::SetWorldPointerSource(gui::UiWorldPointerSource{&snapshot.camera, nullptr});
    gui::UpdateLayout(scene);
    UI_CHECK(t, root.canvasWorldValid);
    UI_CHECK(t, std::abs(root.canvasPerUnit - 2.0f * 5.0f * std::tan(glm::radians(30.0f)) / 600.0f) <
                    1.0e-6f);

    // 统一出口投影：按钮中心 UI(110,70) → 像素；真 3D 射线拾取命中按钮；指针换算回 UI 坐标。
    const glm::vec2 btnUi{110.0f, 70.0f};
    const glm::vec2 btnPx = ProjectCanvasPoint(snapshot.camera, root, btnUi, kWidth, kHeight);
    glm::vec3 rayOrigin{};
    glm::vec3 rayDir{};
    UI_CHECK(t, snapshot.camera.ScreenPointToRay(btnPx, vp, rayOrigin, rayDir));
    UI_CHECK(t, gui::PickUIEntityWorld3D(scene, rayOrigin, rayDir) == button.id);
    glm::vec2 resolvedUi{};
    UI_CHECK(t, gui::ResolveCanvasPointerUI(
                    canvas, btnPx, gui::UiWorldPointerSource{&snapshot.camera, nullptr}, resolvedUi));
    UI_CHECK(t, glm::length(resolvedUi - btnUi) < 0.1f);

    // 播放态点击按钮。
    {
        MouseMovedEvent move(btnPx.x, btnPx.y);
        UI_CHECK(t, gui::UISystem::HandleEvent(scene, move, &btnPx));
        UI_CHECK(t, gui::UISystem::HoveredEntity() == button.id);
        MouseButtonPressedEvent press(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(scene, press, &btnPx));
        MouseButtonReleasedEvent release(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(scene, release, &btnPx));
        UI_CHECK(t, clicks == 1);
    }

    // 播放态拖动滑条（10% → 60%）。
    const glm::vec2 sliderStartPx =
        ProjectCanvasPoint(snapshot.camera, root, glm::vec2{120.0f, 235.0f}, kWidth, kHeight);
    const glm::vec2 sliderEndPx =
        ProjectCanvasPoint(snapshot.camera, root, glm::vec2{220.0f, 235.0f}, kWidth, kHeight);
    {
        MouseMovedEvent move(sliderStartPx.x, sliderStartPx.y);
        gui::UISystem::HandleEvent(scene, move, &sliderStartPx);
        MouseButtonPressedEvent press(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(scene, press, &sliderStartPx));
        UI_CHECK(t, std::abs(slider.value - 0.1f) < 0.02f);
        MouseMovedEvent dragMove(sliderEndPx.x, sliderEndPx.y);
        UI_CHECK(t, gui::UISystem::HandleEvent(scene, dragMove, &sliderEndPx));
        UI_CHECK(t, std::abs(slider.value - 0.6f) < 0.02f);
        UI_CHECK(t, std::abs(lastSliderValue - slider.value) < 1.0e-6f);
        MouseButtonReleasedEvent release(MouseButton::Left);
        gui::UISystem::HandleEvent(scene, release, &sliderEndPx);
    }

    // 相机后移一倍：SS 画布屏幕位置/尺寸不变，仍可拾取与点击。
    cameraEntity.transform.SetLocalPosition({0.0f, 0.0f, 20.0f});
    scene.RefreshTransforms();
    gui::UiCameraSnapshot snapshot2;
    UI_CHECK(t, ResolveUiCameraTarget(scene, EntityId{}, snapshot2) ==
                    gui::UiCameraResolveResult::Ok);
    snapshot2.camera.SetViewport(vp);
    gui::UISystem::SetWorldPointerSource(gui::UiWorldPointerSource{&snapshot2.camera, nullptr});
    gui::UpdateLayout(scene);
    UI_CHECK(t, root.canvasWorldValid);
    const glm::vec2 btnPx2 = ProjectCanvasPoint(snapshot2.camera, root, btnUi, kWidth, kHeight);
    UI_CHECK(t, glm::length(btnPx2 - btnPx) < 0.5f);
    UI_CHECK(t, snapshot2.camera.ScreenPointToRay(btnPx2, vp, rayOrigin, rayDir));
    UI_CHECK(t, gui::PickUIEntityWorld3D(scene, rayOrigin, rayDir) == button.id);
    {
        MouseMovedEvent move(btnPx2.x, btnPx2.y);
        UI_CHECK(t, gui::UISystem::HandleEvent(scene, move, &btnPx2));
        UI_CHECK(t, gui::UISystem::HoveredEntity() == button.id);
        MouseButtonPressedEvent press(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(scene, press, &btnPx2));
        MouseButtonReleasedEvent release(MouseButton::Left);
        UI_CHECK(t, gui::UISystem::HandleEvent(scene, release, &btnPx2));
        UI_CHECK(t, clicks == 2);
    }

    gui::UISystem::Reset();
}

// Unity 对照：Overlay 画布在编辑器 Scene 视图与运行时都保持屏幕空间（忽略 Transform/相机），
// 不参与 3D 世界渲染与 3D 射线拾取；改 Transform 不影响命中。
void TestOverlayStaysScreenSpaceIn3D(TestContext& t) {
    const Extent2D vp{kViewportW, kViewportH};
    UiFixture f;
    BuildFixture(f);
    f.worldRoot->transform.SetLocalPosition({100.0f, 0.0f, 0.0f});
    f.overlayRoot->transform.SetLocalPosition({5.0f, 2.0f, 1.0f});
    f.scene.RefreshTransforms();
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(vp);
    gui::UpdateLayout(f.scene);
    auto* overlayRoot = f.overlayRoot->Get<gui::UIRoot>();
    UI_CHECK(t, overlayRoot != nullptr);
    if (overlayRoot == nullptr) {
        gui::UISystem::Reset();
        return;
    }
    UI_CHECK(t, !overlayRoot->canvasWorldValid);
    UI_CHECK(t, !overlayRoot->worldPlaneValid);
    UI_CHECK(t, std::abs(overlayRoot->canvasRect.width - static_cast<float>(kViewportW)) < 1.0e-4f);
    UI_CHECK(t, std::abs(overlayRoot->canvasRect.height - static_cast<float>(kViewportH)) < 1.0e-4f);
    // 屏幕空间命中仍然有效（忽略 Transform 偏移）。
    UI_CHECK(t, gui::PickUIEntity(f.scene, glm::vec2{110.0f, 70.0f}) == f.overlayButton->id);
    // 3D 射线不会命中 Overlay（它不在世界坐标里）。
    const Camera3D camera = MakeTestCamera();
    glm::vec3 rayOrigin{};
    glm::vec3 rayDir{};
    UI_CHECK(t, camera.ScreenPointToRay(glm::vec2{400.0f, 300.0f}, vp, rayOrigin, rayDir));
    UI_CHECK(t, gui::PickUIEntityWorld3D(f.scene, rayOrigin, rayDir).IsNull());
    // 参考分辨率在 Overlay 屏幕空间下不改变画布像素尺寸（constantPixel 恒等视口）。
    overlayRoot->referenceResolution = glm::vec2{1080.0f, 720.0f};
    gui::UpdateLayout(f.scene);
    UI_CHECK(t, std::abs(overlayRoot->canvasRect.width - static_cast<float>(kViewportW)) < 1.0e-4f);
    UI_CHECK(t, std::abs(overlayRoot->canvasRect.height - static_cast<float>(kViewportH)) < 1.0e-4f);
    gui::UISystem::Reset();
}

// 编辑器 2D 视图：ScreenSpaceCamera 画布按屏幕空间预览（参考分辨率、视口高度适配居中），
// 可像 Overlay 一样点选/拖动；无场景相机也能显示/命中（不再要求必须存在 UI 相机）。
void TestSsCamera2DPreview(TestContext& t) {
    Scene scene{"sscam_2d_preview"};
    Entity& cameraEntity = scene.CreateEntity("MainCamera");
    cameraEntity.Add<Camera>();
    cameraEntity.transform.SetLocalPosition({0.0f, 0.0f, 10.0f});
    Entity& canvas = scene.CreateEntity("SSCanvas");
    auto& root = canvas.Add<gui::UIRoot>();
    root.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    root.referenceResolution = {800.0f, 600.0f};
    root.planeDistance = 5.0f;
    auto& rootLayout = canvas.Add<gui::UILayout>();
    rootLayout.anchorMin = {0.0f, 0.0f};
    rootLayout.anchorMax = {1.0f, 1.0f};
    rootLayout.offset = {0.0f, 0.0f, 0.0f, 0.0f};
    rootLayout.pivot = {0.5f, 0.5f};
    Entity& button = scene.CreateEntity("Button");
    button.transform.SetParent(&canvas.transform);
    auto& buttonLayout = button.Add<gui::UILayout>();
    buttonLayout.anchorMin = {0.0f, 0.0f};
    buttonLayout.anchorMax = {0.0f, 0.0f};
    buttonLayout.offset = {50.0f, 50.0f, 120.0f, 40.0f};
    buttonLayout.pivot = {0.0f, 0.0f};
    button.Add<gui::UIButton>();
    scene.RefreshTransforms();

    const Extent2D vp{1280, 720};
    TestCameraResolverSlot slot{&scene};
    gui::UiCameraResolver resolver;
    resolver.context = &slot;
    resolver.resolve = &TestCameraResolverFn;
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(vp);
    gui::SetUiCameraResolver(resolver);
    gui::SetUiSsCamera2DPreview(true);
    gui::UpdateLayout(scene);

    // 参考分辨率 800×600，视口 1280×720：按高度适配 scale=1.2，画布居中。
    // UI 中心 (400,300) → 视口中心 (640,360)；按钮中心 (110,70) → (292,84)。
    const glm::vec2 buttonPx{292.0f, 84.0f};
    UI_CHECK(t, gui::PickUIEntity(scene, buttonPx) == button.id);
    UI_CHECK(t, gui::PickUIEntity(scene, glm::vec2{640.0f, 360.0f}).IsNull());
    glm::vec2 uiPoint{0.0f, 0.0f};
    UI_CHECK(t, gui::ResolveCanvasPointerUI(canvas, buttonPx, gui::UiWorldPointerSource{}, uiPoint));
    UI_CHECK(t, glm::length(uiPoint - glm::vec2{110.0f, 70.0f}) < 0.01f);

    // 关闭 2D 预览（3D 视图）：不再按屏幕空间命中（需 3D 相机指针来源走世界平面）。
    gui::SetUiSsCamera2DPreview(false);
    gui::UpdateLayout(scene);
    UI_CHECK(t, gui::PickUIEntity(scene, buttonPx).IsNull());
    UI_CHECK(t, !gui::ResolveCanvasPointerUI(canvas, buttonPx, gui::UiWorldPointerSource{}, uiPoint));

    // 无场景相机也能在 2D 预览下显示/命中（不再要求必须存在 UI 相机）。
    Scene emptyScene{"sscam_2d_preview_nocam"};
    Entity& emptyCanvas = emptyScene.CreateEntity("SSCanvas");
    auto& emptyRoot = emptyCanvas.Add<gui::UIRoot>();
    emptyRoot.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    emptyRoot.referenceResolution = {800.0f, 600.0f};
    auto& emptyRootLayout = emptyCanvas.Add<gui::UILayout>();
    emptyRootLayout.anchorMin = {0.0f, 0.0f};
    emptyRootLayout.anchorMax = {1.0f, 1.0f};
    emptyRootLayout.offset = {0.0f, 0.0f, 0.0f, 0.0f};
    emptyRootLayout.pivot = {0.5f, 0.5f};
    Entity& emptyButton = emptyScene.CreateEntity("Button");
    emptyButton.transform.SetParent(&emptyCanvas.transform);
    auto& emptyButtonLayout = emptyButton.Add<gui::UILayout>();
    emptyButtonLayout.anchorMin = {0.0f, 0.0f};
    emptyButtonLayout.anchorMax = {0.0f, 0.0f};
    emptyButtonLayout.offset = {50.0f, 50.0f, 120.0f, 40.0f};
    emptyButtonLayout.pivot = {0.0f, 0.0f};
    emptyButton.Add<gui::UIButton>();
    emptyScene.RefreshTransforms();
    slot.scene = &emptyScene;
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(vp);
    gui::SetUiCameraResolver(resolver);
    gui::SetUiSsCamera2DPreview(true);
    gui::UpdateLayout(emptyScene);
    UI_CHECK(t, !emptyRoot.canvasWorldValid); // 无场景相机：3D 世界平面无效
    UI_CHECK(t, gui::PickUIEntity(emptyScene, buttonPx) == emptyButton.id);
    UI_CHECK(t, gui::ResolveCanvasPointerUI(emptyCanvas, buttonPx, gui::UiWorldPointerSource{},
                                            uiPoint));
    UI_CHECK(t, glm::length(uiPoint - glm::vec2{110.0f, 70.0f}) < 0.01f);
    gui::UISystem::Reset();
}

// P3 体验修复：相机模式可任意指定目标相机；3D 视图无可用场景相机时兜底视图相机（缩小预览）。
void TestCameraSelectionAndFallback(TestContext& t) {
    const Extent2D vp{kViewportW, kViewportH};
    Scene scene{"ui_selftest_camera_select"};
    Entity& camA = scene.CreateEntity("CamA");
    auto& compA = camA.Add<Camera>();
    compA.fovY = 50.0f;
    compA.priority = 1;
    camA.transform.SetLocalPosition({1.0f, 2.0f, 10.0f});
    Entity& camB = scene.CreateEntity("CamB");
    auto& compB = camB.Add<Camera>();
    compB.fovY = 70.0f;
    compB.priority = 5;
    camB.transform.SetLocalPosition({5.0f, 0.0f, 8.0f});
    scene.RefreshTransforms();

    gui::UiCameraSnapshot snapshot;
    // 自动：活动相机（高优先级 CamB）。
    UI_CHECK(t, ResolveUiCameraTargetOrFallback(scene, EntityId{}, nullptr, snapshot) ==
                    gui::UiCameraResolveResult::Ok);
    UI_CHECK(t, glm::length(snapshot.camera.Position() - glm::vec3{5.0f, 0.0f, 8.0f}) < 1.0e-3f);
    UI_CHECK(t, std::abs(snapshot.previewScale - 1.0f) < 1.0e-6f);
    // 任意指定低优先级 CamA：解析结果必须跟随指定相机，而不是活动相机。
    snapshot = gui::UiCameraSnapshot{};
    UI_CHECK(t, ResolveUiCameraTargetOrFallback(scene, camA.id, nullptr, snapshot) ==
                    gui::UiCameraResolveResult::Ok);
    UI_CHECK(t, glm::length(snapshot.camera.Position() - glm::vec3{1.0f, 2.0f, 10.0f}) < 1.0e-3f);
    UI_CHECK(t, std::abs(snapshot.camera.FovYDegrees() - 50.0f) < 1.0e-3f);
    UI_CHECK(t, std::abs(snapshot.previewScale - 1.0f) < 1.0e-6f);

    // 无场景相机 + 3D 视图兜底相机：Ok + 预览缩小比例 0.5。
    Scene emptyScene{"ui_selftest_camera_fallback"};
    const Camera3D viewCamera = MakeTestCamera();
    snapshot = gui::UiCameraSnapshot{};
    UI_CHECK(t, ResolveUiCameraTargetOrFallback(emptyScene, EntityId{}, &viewCamera, snapshot) ==
                    gui::UiCameraResolveResult::Ok);
    UI_CHECK(t, glm::length(snapshot.camera.Position() - viewCamera.Position()) < 1.0e-4f);
    UI_CHECK(t, std::abs(snapshot.previewScale - 0.5f) < 1.0e-6f);
    // 2D 视图（无兜底相机）→ 无可用目标不绘制。
    UI_CHECK(t, ResolveUiCameraTargetOrFallback(emptyScene, EntityId{}, nullptr, snapshot) ==
                    gui::UiCameraResolveResult::Invalid);

    // 显式指向存在但非 Camera 实体：不回落（即使有视图相机）。
    Entity& plain = emptyScene.CreateEntity("Plain");
    UI_CHECK(t, ResolveUiCameraTargetOrFallback(emptyScene, plain.id, &viewCamera, snapshot) ==
                    gui::UiCameraResolveResult::Invalid);

    // 兜底预览比例参与 SS-Camera 画布 perUnit 解算（缩小 50%）。
    Entity& canvasEntity = emptyScene.CreateEntity("SSCanvas");
    auto& root = canvasEntity.Add<gui::UIRoot>();
    root.renderMode = gui::UIRootRenderMode::ScreenSpaceCamera;
    root.referenceResolution = {1280.0f, 720.0f};
    root.planeDistance = 5.0f;
    emptyScene.RefreshTransforms();

    struct FallbackSlot {
        Scene* scene = nullptr;
        const Camera3D* viewCamera = nullptr;
    };
    FallbackSlot slot{&emptyScene, &viewCamera};
    const auto resolveFn = [](void* context, EntityId targetCamera,
                              gui::UiCameraSnapshot& out) {
        auto* s = static_cast<FallbackSlot*>(context);
        return ResolveUiCameraTargetOrFallback(*s->scene, targetCamera, s->viewCamera, out);
    };
    gui::UiCameraResolver resolver;
    resolver.context = &slot;
    resolver.resolve = +resolveFn;
    gui::UISystem::Reset();
    gui::UISystem::BeginFrame(vp);
    gui::SetUiCameraResolver(resolver);
    gui::UpdateLayout(emptyScene);
    const float fullPer = 2.0f * 5.0f * std::tan(glm::radians(30.0f)) / 720.0f;
    UI_CHECK(t, root.canvasWorldValid);
    UI_CHECK(t, std::abs(root.canvasPerUnit - fullPer * 0.5f) < 1.0e-6f);
    gui::UISystem::Reset();
}

} // namespace

int RunUiSelfTest() {
    TestContext t;
    std::printf("[UiSelfTest] begin\n");
    TestCamera3DRay(t);
    TestUnifiedHitsAndOverlayPriority(t);
    TestWorldPointerInteraction(t);
    TestParallelAndBehindMiss(t);
    TestDeterministicSave(t);
    TestCanvasCreationPlacementE2(t);
    TestCanvasUndoAndModeSwitchE2(t);
    TestSsCameraSerializationE3(t);
    TestSsCameraViewportScaleE3(t);
    TestSsCameraPointerInteractionE3(t);
    TestOverlayStaysScreenSpaceIn3D(t);
    TestSsCamera2DPreview(t);
    TestCameraSelectionAndFallback(t);
    std::printf("[UiSelfTest] checks=%d failures=%d\n", t.checks, t.failures);
    return t.failures;
}

} // namespace gs::editor
