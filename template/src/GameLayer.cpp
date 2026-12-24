#include "GameLayer.h"

#include <cmath>

#include "app/EngineContext.h"
#include "core/Log.h"
#include "foundation/Renderer2DFactory.h"
#include "foundation/ResourceManager.h"
#include "framework/Components.h"
#include "framework/Scene.h"
#include "framework/SceneManager.h"
#include "physics/GamePhysics.h"
#include "render/Device.h"
#include "render/Renderer2D.h"

namespace gs {

namespace {

// 物理门面冒烟：3D 盒体自由落体 1 秒应明显下降，向下射线应命中地面。
// 结果只写日志，不在画面上展示——门面的用途是"引擎物理重构时这里改一处"。
bool SmokeTestPhysicsFacade() {
    if (!PhysicsInit(Vec3{0.0f, -9.8f, 0.0f})) {
        GS_LOG_WARN("GameLayer: 物理门面初始化失败（画面不受影响）");
        return false;
    }
    const BodyId ground = AddBoxBody(Vec3{0.0f, -0.5f, 0.0f}, Vec3{10.0f, 0.5f, 10.0f}, 0.0f);
    const BodyId box = AddBoxBody(Vec3{0.0f, 4.0f, 0.0f}, Vec3{0.5f, 0.5f, 0.5f}, 1.0f);
    if (ground < 0 || box < 0) {
        GS_LOG_WARN("GameLayer: 物理门面创建刚体失败（ground={}, box={}）", ground, box);
        PhysicsShutdown();
        return false;
    }
    for (int i = 0; i < 90; ++i) {
        PhysicsStep(1.0f / 60.0f);
    }
    Vec3 boxPos{};
    const bool gotPos = GetBodyPosition(box, boxPos);
    RayHit hit{};
    const bool rayHit = Raycast(Vec3{0.0f, 2.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, 10.0f, hit);
    PhysicsShutdown();

    const bool fell = gotPos && boxPos.y < 3.5f;
    const bool ok = fell && rayHit && hit.hit;
    GS_LOG_INFO("GameLayer: 物理门面冒烟 {}（box.y={:.3f}，rayHit={}，dist={:.3f}）",
                ok ? "PASS" : "FAIL", boxPos.y, hit.hit, hit.distance);
    return ok;
}

} // namespace

GameLayer::GameLayer() = default;
GameLayer::~GameLayer() = default;

void GameLayer::OnAttach(EngineContext& ctx) {
    Layer::OnAttach(ctx);
    ctx.device.SetClearColor(Color{0.06f, 0.07f, 0.10f, 1.0f});

    m_Renderer = CreateSpriteRenderer();
    if (m_Renderer == nullptr) {
        GS_LOG_ERROR("GameLayer: 2D 渲染器创建失败（检查 assets/shaders/gl 是否完整）");
    }

    m_Scenes = std::make_unique<SceneManager>();
    // T1-A：物理固定步从 EngineContext 的权威时间配置派生，避免与逻辑固定步分叉。
    m_Scenes->ConfigureTime(ctx.time);
    // 模板起步只用 SpriteRenderer + 物理门面；需要组件式物理时再打开（会在场景上挂物理世界）。
    m_Scenes->SetPhysicsEnabled(false);

    auto scene = std::make_unique<Scene>("Main");
    Entity& player = scene->CreateEntity("Player", "player");
    player.transform.SetLocalPosition(m_Home);
    auto& sprite = player.Add<SpriteRenderer>();
    sprite.texturePath = "textures/ui_atlas.png";
    sprite.texture = ctx.resources.LoadTexture(sprite.texturePath);
    sprite.uv = Rect{0.0f, 0.0f, 0.25f, 0.25f};
    sprite.size = {96.0f, 96.0f};
    sprite.layer = 1;
    sprite.color = {1.0f, 0.9f, 0.75f, 1.0f};
    m_Player = &player;

    m_Scenes->Push(std::move(scene));

    m_Camera.SetViewport(ctx.renderSize);
    m_Camera.SetPosition({static_cast<float>(ctx.renderSize.width) * 0.5f,
                          static_cast<float>(ctx.renderSize.height) * 0.5f});

    SmokeTestPhysicsFacade();
    GS_LOG_INFO("GameLayer: 已挂载（窗口 {}x{}，Player 实体已创建）",
                ctx.renderSize.width, ctx.renderSize.height);
}

void GameLayer::OnDetach() {
    m_Player = nullptr;
    m_Scenes.reset();
    m_Renderer.reset();
    Layer::OnDetach();
}

void GameLayer::OnUpdate(float dt) {
    if (m_Ctx != nullptr) {
        const Extent2D size = m_Ctx->renderSize;
        if (size.width != m_Camera.Viewport().width || size.height != m_Camera.Viewport().height) {
            m_Camera.SetViewport(size);
            m_Camera.SetPosition({static_cast<float>(size.width) * 0.5f,
                                  static_cast<float>(size.height) * 0.5f});
        }
    }

    m_Elapsed += dt;
    if (m_Player != nullptr) {
        const float offset = std::sin(m_Elapsed * 1.5f) * 180.0f;
        m_Player->transform.SetLocalPosition(glm::vec2{m_Home.x + offset, m_Home.y});
        m_Player->transform.SetLocalRotation(std::sin(m_Elapsed * 1.5f) * 0.25f);
    }
    if (m_Scenes != nullptr) {
        m_Scenes->Update(dt);
    }
}

void GameLayer::OnRender() {
    if (m_Renderer == nullptr || m_Scenes == nullptr) {
        return;
    }
    if (m_Ctx != nullptr) {
        m_Ctx->device.Clear(); // 清屏是"画这一帧"的第一件事，引擎不代劳
    }
    m_Renderer->BeginScene(m_Camera);
    m_Scenes->RenderScenes(*m_Renderer);
    m_Renderer->EndScene();
}

} // namespace gs
