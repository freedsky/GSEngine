#include "GameLayer.h"

#include <cmath>
#include <memory>

#include "app/EngineContext.h"
#include "scripting/ScriptComponent.h"
#include "core/Log.h"
#include "foundation/Renderer2DFactory.h"
#include "foundation/ResourceManager.h"
#include "framework/Components.h"
#include "framework/Scene.h"
#include "framework/SceneManager.h"
#include "render/Device.h"
#include "render/Renderer2D.h"

namespace gs {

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
    // 模板起步只用 SpriteRenderer；需要组件式物理时再打开（会在场景上挂物理世界）。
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
    // S4.2：挂模板示例脚本 Spinner（脚本工程 scripts/Spinner.cs 编译进 Scripts.dll）。
    auto spinner = std::make_unique<ScriptComponent>("Spinner");
    spinner->SetFields({{"speed", 90.0}, {"clockwise", true}});
    (void)player.Add(std::move(spinner));
    m_Player = &player;

    m_Scenes->Push(std::move(scene));

    m_Camera.SetViewport(ctx.renderSize);
    m_Camera.SetPosition({static_cast<float>(ctx.renderSize.width) * 0.5f,
                          static_cast<float>(ctx.renderSize.height) * 0.5f});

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
        // 旋转交由 Spinner 脚本（ScriptComponent）驱动。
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
