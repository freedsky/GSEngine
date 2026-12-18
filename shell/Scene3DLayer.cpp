#include "shell/Scene3DLayer.h"

#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <string>

#include <glm/gtc/matrix_transform.hpp>

#include "app/EngineContext.h"
#include "assets/Image.h"
#include "assets/loaders/BmFontLoader.h"
#include "core/Log.h"
#include "foundation/Renderer2DFactory.h"
#include "foundation/Renderer3DFactory.h"
#include "foundation/ResourceManager.h"
#include "render/Device.h"
#include "render/Framebuffer.h"
#include "render/Mesh.h"
#include "render/Renderer2D.h"
#include "render/Renderer3D.h"
#include "render/Texture.h"

namespace gs {
namespace {

// 深蓝底与 2D Shell 接近，但略偏冷，让 3D 的暖色立方体跳出来。
constexpr Color kClearColor{0.055f, 0.075f, 0.105f, 1.0f};

constexpr const char* kFontPath = "fonts/yahei16.fnt";

// 程序化棋盘格贴图：64×64、8×8 像素一格，走 Linear + mipmap + Repeat，
// 同时覆盖两个后端的 mipmap 上传与线性过滤路径。
Image MakeCheckerImage() {
    constexpr int kSize = 64;
    constexpr int kCell = 8;
    Image image;
    image.width = kSize;
    image.height = kSize;
    image.channels = 4;
    image.pixels.resize(static_cast<std::size_t>(kSize * kSize * 4));

    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const bool light = ((x / kCell) + (y / kCell)) % 2 == 0;
            const u8 r = light ? 212 : 104;
            const u8 g = light ? 204 : 116;
            const u8 b = light ? 188 : 136;
            u8* pixel = image.PixelAt(x, y);
            pixel[0] = r;
            pixel[1] = g;
            pixel[2] = b;
            pixel[3] = 255;
        }
    }
    return image;
}

glm::mat4 MakeModel(const glm::vec3& position, const glm::vec3& scale, float rotateY,
                    float rotateX = 0.0f) {
    glm::mat4 model(1.0f);
    model = glm::translate(model, position);
    model = glm::rotate(model, rotateY, glm::vec3{0.0f, 1.0f, 0.0f});
    if (rotateX != 0.0f) {
        model = glm::rotate(model, rotateX, glm::vec3{1.0f, 0.0f, 0.0f});
    }
    model = glm::scale(model, scale);
    return model;
}

} // namespace

Scene3DLayer::Scene3DLayer() = default;
Scene3DLayer::~Scene3DLayer() = default;

void Scene3DLayer::OnAttach(EngineContext& ctx) {
    Layer::OnAttach(ctx);

    // ① 3D 渲染器（走公共工厂：自动按当前激活后端选择 GL / VK 实现）。
    m_Renderer3D = CreateMeshRenderer();
    if (m_Renderer3D == nullptr) {
        GS_LOG_ERROR("Scene3D: Renderer3D 创建失败，3D 画面不可用（2D HUD 仍可显示）");
    }

    // ② 2D 渲染器：同帧在 3D 之上画 HUD（两个渲染器实例彼此独立）。
    m_Renderer2D = CreateSpriteRenderer();
    if (m_Renderer2D == nullptr) {
        GS_LOG_WARN("Scene3D: Renderer2D 创建失败，HUD 不可用（不影响 3D 画面）");
    }

    // ③ 程序化网格：单位立方体 + 地面平面。
    m_BoxMesh = Mesh::Create(MakeBoxMeshData(glm::vec3{1.0f, 1.0f, 1.0f}));
    m_GroundMesh = Mesh::Create(MakePlaneMeshData(14.0f, 14.0f, 1));
    if (!m_BoxMesh || !m_GroundMesh) {
        GS_LOG_ERROR("Scene3D: 网格创建失败");
        m_BoxMesh.reset();
        m_GroundMesh.reset();
    }

    // ④ 棋盘格贴图（Linear + mipmap + Repeat）。
    TextureDesc checkerDesc;
    checkerDesc.filter = TextureFilter::Linear;
    checkerDesc.wrap = TextureWrap::Repeat;
    checkerDesc.mipmap = true;
    checkerDesc.sRGB = false;
    m_CheckerTexture = CreateTexture(MakeCheckerImage(), checkerDesc);
    if (!m_CheckerTexture) {
        GS_LOG_WARN("Scene3D: 棋盘格贴图创建失败，地面将使用白纹理");
    }

    // ⑤ 相机：固定的斜俯视角，看向场景中心。
    m_Camera3D.SetPosition({5.2f, 4.2f, 7.5f});
    m_Camera3D.SetTarget({0.0f, 0.9f, -0.3f});
    m_Camera3D.SetUp({0.0f, 1.0f, 0.0f});
    m_Camera3D.SetPerspective(45.0f, 0.1f, 100.0f);
    m_Camera3D.SetViewport(ctx.renderSize);

    // ⑥ 2D HUD 相机：与 EngineShellLayer 相同的世界=像素约定。
    m_Camera2D.SetViewport(ctx.renderSize);
    m_Camera2D.SetPosition({static_cast<float>(ctx.renderSize.width) * 0.5f,
                            static_cast<float>(ctx.renderSize.height) * 0.5f});

    // ⑦ 字体（可选：失败只影响 HUD 文字，3D 场景照常渲染）。
    const std::optional<FontData> font = BmFontLoader::LoadFromFile(kFontPath);
    if (!font) {
        GS_LOG_WARN("Scene3D: 字体加载失败 {}，HUD 文字不可用", kFontPath);
    } else {
        m_Font = *font;
        const ITexture* atlas = ctx.resources.LoadTexture(m_Font.PagePath());
        if (atlas == nullptr || !m_Text.SetFont(&m_Font, atlas)) {
            GS_LOG_WARN("Scene3D: 字体图集绑定失败 {}，HUD 文字不可用", m_Font.PagePath());
        }
    }

    ctx.device.SetClearColor(kClearColor);

    m_Scene3DReady = m_Renderer3D != nullptr && m_BoxMesh != nullptr && m_GroundMesh != nullptr;
    GS_LOG_INFO("Scene3D: 就绪={} | 渲染目标 {}x{} | 深度={} | F1 控制台 · 3D + 2D HUD",
                m_Scene3DReady ? "是" : "否", ctx.renderSize.width, ctx.renderSize.height,
                (ctx.framebuffer != nullptr && ctx.framebuffer->HasDepth()) ? "有" : "无");
}

void Scene3DLayer::OnDetach() {
    // 顺序：先渲染器（借用了纹理/网格），再释放本层自己的 GPU 资源。
    m_Renderer2D.reset();
    m_Renderer3D.reset();
    m_Text.SetFont(nullptr, nullptr);
    m_CheckerTexture.reset();
    m_GroundMesh.reset();
    m_BoxMesh.reset();
    m_Scene3DReady = false;
    Layer::OnDetach();
}

void Scene3DLayer::OnUpdate(float dt) {
    m_Time += dt;
}

void Scene3DLayer::OnRender() {
    if (m_Ctx == nullptr || (m_Renderer2D == nullptr && !m_Scene3DReady)) {
        return;
    }
    EngineContext& ctx = *m_Ctx;
    Renderer3DStats stats3d{};

    // 3D 需要"渲染器与网格就绪 + 带深度附件的离屏目标"；缺任一项只跳过 3D 阶段
    // （警告一次，不崩溃），后面的 2D HUD 照常叠加在清屏色上。
    const bool depthMissing = ctx.framebuffer == nullptr || !ctx.framebuffer->HasDepth();
    const bool canDraw3D = m_Scene3DReady && !depthMissing;
    if (m_Scene3DReady && depthMissing && !m_LoggedMissingDepth) {
        m_LoggedMissingDepth = true;
        GS_LOG_WARN("Scene3D: 当前没有带深度的离屏目标（需要 --scene=3d 的虚拟分辨率 + depthBuffer=true），3D 画面被跳过");
    }

    if (canDraw3D) {
        // ---- 3D 阶段 ----
        ctx.device.Clear();              // 颜色清到清屏色
        ctx.framebuffer->ClearDepth();   // 深度清到 1.0

        m_Renderer3D->BeginScene(m_Camera3D);

        // 地面（棋盘格贴图，不透明）
        m_Renderer3D->DrawMesh(*m_GroundMesh, glm::mat4(1.0f), m_CheckerTexture.get(),
                               glm::vec4{1.0f, 1.0f, 1.0f, 1.0f});

        // 后方小立方体（会被中央立方体部分遮挡，用来验证深度缓冲）
        m_Renderer3D->DrawMesh(*m_BoxMesh,
                               MakeModel({0.2f, 0.45f, -3.0f}, {0.9f, 0.9f, 0.9f}, 0.7f),
                               nullptr, glm::vec4{0.62f, 0.55f, 0.95f, 1.0f});

        // 左侧高柱
        m_Renderer3D->DrawMesh(*m_BoxMesh,
                               MakeModel({-2.8f, 1.6f, -1.6f}, {0.9f, 3.2f, 0.9f}, 0.35f),
                               nullptr, glm::vec4{0.95f, 0.48f, 0.42f, 1.0f});

        // 中央旋转立方体
        m_Renderer3D->DrawMesh(*m_BoxMesh,
                               MakeModel({0.0f, 0.9f, 0.0f}, {1.8f, 1.8f, 1.8f}, m_Time * 0.6f,
                                         m_Time * 0.25f),
                               nullptr, glm::vec4{1.0f, 0.92f, 0.78f, 1.0f});

        // 环绕的青色小立方体
        const float orbit = m_Time * 0.9f;
        m_Renderer3D->DrawMesh(
            *m_BoxMesh,
            MakeModel({std::cos(orbit) * 2.6f, 0.55f, std::sin(orbit) * 2.6f}, {0.9f, 0.9f, 0.9f},
                      -orbit),
            nullptr, glm::vec4{0.35f, 0.85f, 0.95f, 1.0f});

        // 右上方悬浮立方体
        m_Renderer3D->DrawMesh(*m_BoxMesh,
                               MakeModel({2.6f, 2.6f, -1.4f}, {0.8f, 0.8f, 0.8f}, -m_Time * 0.8f, 0.5f),
                               nullptr, glm::vec4{1.0f, 0.82f, 0.35f, 1.0f});

        m_Renderer3D->EndScene();
        stats3d = m_Renderer3D->Stats();
    } else if (m_Renderer2D != nullptr) {
        // 3D 未画：只清颜色，保证 HUD 下方是确定背景而不是上一帧残留。
        ctx.device.Clear();
    }

    // ---- 2D 阶段（同帧叠加在 3D 之上；3D EndScene 已恢复混合/深度状态）----
    if (m_Renderer2D == nullptr) {
        return;
    }
    // 统计拷贝要在 EndScene 前取：BeginScene 会清零（与 EngineShellLayer 相同的时序约定）。
    m_Renderer2D->BeginScene(m_Camera2D);

    // 半透明 HUD 底板：证明 2D 混合在 3D 场景之上正确工作。
    m_Renderer2D->DrawQuad({176.0f, 44.0f}, {344.0f, 64.0f}, {0.03f, 0.05f, 0.09f, 0.72f},
                           200, 0);

    if (m_Text.IsReady()) {
        TextStyle title;
        title.color = glm::vec4{0.92f, 0.95f, 1.0f, 1.0f};
        title.layer = 201;
        m_Text.Draw(*m_Renderer2D, "GSEngine · 3D 渲染示例", {16.0f, 14.0f}, title);

        TextStyle body;
        body.color = glm::vec4{0.58f, 0.72f, 0.86f, 1.0f};
        body.layer = 201;
        m_Text.Draw(*m_Renderer2D,
                    std::format("3D drawCalls={} triangles={} · --scene=2d 切回 2D · F1 控制台",
                                stats3d.drawCalls, stats3d.triangleCount),
                    {16.0f, 40.0f}, body);
    }

    m_Renderer2D->EndScene();
}

} // namespace gs
