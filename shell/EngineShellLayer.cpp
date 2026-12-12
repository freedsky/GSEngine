#include "shell/EngineShellLayer.h"

#include <format>
#include <optional>
#include <string>

#include "app/EngineContext.h"
#include "assets/loaders/BmFontLoader.h"
#include "core/Color.h"
#include "core/Event.h"
#include "core/Log.h"
#include "foundation/AudioSystem.h"
#include "foundation/Renderer2DFactory.h"
#include "foundation/ResourceManager.h"
#include "platform/Window.h"
#include "render/Device.h"
#include "render/Renderer2D.h"
#include "render/Texture.h"

namespace gs {

namespace {
// 深蓝底：像素风游戏在浅色底下会显得发灰，深色能把白字与后续的图块衬出来。
constexpr eva::Color kClearColor{0.05f, 0.07f, 0.11f, 1.0f};

constexpr const char* kFontPath = "fonts/yahei16.fnt";
} // namespace

void EngineShellLayer::OnAttach(eva::EngineContext& ctx) {
    Layer::OnAttach(ctx);

    // ① 渲染器：着色器源码由工厂读（render 层自己不碰文件）。
    m_Renderer2D = eva::CreateSpriteRenderer();
    if (m_Renderer2D == nullptr) {
        EVA_LOG_ERROR("Shell: Renderer2D 创建失败，画面不会出现（看上面的着色器日志）");
        return;
    }

    // ② 字体：16px 雅黑，含中文。pixel8 只有 95 个 ASCII，画不了下面这几行字。
    const std::optional<eva::FontData> font = eva::BmFontLoader::LoadFromFile(kFontPath);
    if (!font) {
        EVA_LOG_ERROR("Shell: 字体加载失败 {}", kFontPath);
        return;
    }
    m_Font = *font;

    // ③ 纹理：图集归 ResourceManager 所有，这里只借指针。
    const eva::ITexture* atlas = ctx.resources.LoadTexture(m_Font.PagePath());
    if (atlas == nullptr || !m_Text.SetFont(&m_Font, atlas)) {
        EVA_LOG_ERROR("Shell: 字体绑定失败 {}", m_Font.PagePath());
        return;
    }
    if (!m_Overlay.Init(m_Font, atlas)) {
        EVA_LOG_WARN("Shell: 调试 HUD 初始化失败（F2 不会有反应，但不影响主画面）");
    }

    // ④ 相机：视口是整个渲染目标；position 是**视口中心**，
    //    所以世界坐标 = 屏幕坐标（0..320 / 0..240），排文本时不用做任何偏移换算。
    m_Camera.SetViewport(ctx.renderSize);
    m_Camera.SetPosition({static_cast<float>(ctx.renderSize.width) * 0.5f,
                          static_cast<float>(ctx.renderSize.height) * 0.5f});

    ctx.device.SetClearColor(kClearColor);
    m_Ready = true;

    EVA_LOG_INFO("Shell: 就绪 | 渲染目标 {}x{} | 字体 {} | F2 调试面板 · F1 控制台",
                 ctx.renderSize.width, ctx.renderSize.height, kFontPath);
}

void EngineShellLayer::OnDetach() {
    // 只放自己的渲染器。字体图集归 resources，**不能在这里清**——
    // 控制台层还在用同一张图。
    m_Renderer2D.reset();
    m_Text.SetFont(nullptr, nullptr);
    m_Ready = false;
    Layer::OnDetach();
}

void EngineShellLayer::OnUpdate(float dt) {
    m_Time += dt;
    m_Overlay.Update(dt);
}

void EngineShellLayer::OnRender() {
    if (!m_Ready) {
        return;
    }

    // 清屏是"画这一帧"的第一件事，引擎不代劳（否则残影会连成一片）。
    m_Ctx->device.Clear();

    m_Renderer2D->BeginScene(m_Camera);

    // TextStyle::color 是 glm::vec4（渲染层的通用类型），不是引擎的 Color——
    // 在这里转一次，别为了两行字去改渲染层的接口。
    const auto toVec4 = [](const eva::Color& c) { return glm::vec4{c.r, c.g, c.b, c.a}; };

    eva::TextStyle title;
    title.color = toVec4(eva::Color::RGB(235, 240, 255));
    m_Text.Draw(*m_Renderer2D, "GSEngine · 纯引擎宿主", {12.0f, 14.0f}, title);

    eva::TextStyle body;
    body.color = toVec4(eva::Color::RGB(150, 180, 210));
    m_Text.Draw(*m_Renderer2D,
                std::format("渲染目标 {}x{} → 窗口 {}x{}", m_Ctx->renderSize.width,
                            m_Ctx->renderSize.height, m_Ctx->windowSize.width,
                            m_Ctx->windowSize.height),
                {12.0f, 40.0f}, body);
    m_Text.Draw(*m_Renderer2D, "F1 控制台（quit 退出）· F2 调试面板", {12.0f, 62.0f}, body);

    // 一行会呼吸的点：证明 Update 在跳、渲染在刷、时间在走。
    // 用文本而不是画精灵，是因为它顺带证明了字形推进（advance）是对的。
    const int dots = static_cast<int>(m_Time * 6.0f) % 13;
    m_Text.Draw(*m_Renderer2D, std::string(static_cast<std::size_t>(dots) + 1, '.'), {12.0f, 84.0f},
                body);

    // 统计必须在 EndScene 之前拷出来：BeginScene（HUD 内部会调）会把它清零。
    const eva::Renderer2DStats stats = m_Renderer2D->Stats();

    m_Renderer2D->EndScene();

    eva::DebugOverlay::Info info;
    info.stats = stats;
    info.renderSize = m_Ctx->renderSize;
    info.windowSize = m_Ctx->windowSize;
    info.audioValid = m_Ctx->audio.IsValid();
    info.bgm = "—";
    m_Overlay.Draw(*m_Renderer2D, info);
}

bool EngineShellLayer::OnEvent(eva::Event& event) {
    if (event.GetType() != eva::EventType::KeyPressed) {
        return false;
    }
    const auto& key = static_cast<const eva::KeyPressedEvent&>(event);
    if (key.GetKey() == eva::Key::F2 && !key.IsRepeat()) {
        m_Overlay.Toggle();
        return true;
    }
    return false;
}

} // namespace gs
