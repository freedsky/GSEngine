#include "render/Renderer3D.h"

#include "render/backend/gl/GLInternal.h"

#include <glad/glad.h>

#include <memory>

#include "assets/Image.h"
#include "core/Log.h"
#include "render/Buffer.h"
#include "render/Camera3D.h"
#include "render/Mesh.h"
#include "render/Shader.h"
#include "render/Texture.h"

namespace gs {
namespace {

// 与 mesh.vert 的 layout(location = N) 一致（由 Mesh::Create 的 AddAttribute 设置）。
// 这里只需要知道 VAO 里已经记录好属性布局，绘制时直接绑定 VAO。

// 持续性的错误只告警一次：这些条件每帧都可能成立，不设标志会刷屏。
bool g_LoggedNotInScene = false;
bool g_LoggedInvalidMesh = false;
bool g_LoggedInvalidTexture = false;

// 内置 1×1 白纹理：texture == nullptr 时使用（纯色 × tint）。
// 过滤/环绕与 Renderer2D 的保持一致（Nearest + ClampToEdge）。
std::shared_ptr<ITexture> CreateWhiteTexture() {
    Image white;
    white.width = 1;
    white.height = 1;
    white.channels = 4;
    white.pixels.assign(4, 255);

    TextureDesc desc;
    desc.filter = TextureFilter::Nearest;
    desc.wrap = TextureWrap::ClampToEdge;
    return gl::CreateTexture(white, desc);
}

class GLRenderer3D final : public IRenderer3D {
public:
    explicit GLRenderer3D(const ShaderSource& meshShader);
    ~GLRenderer3D() override;

    GLRenderer3D(const GLRenderer3D&) = delete;
    GLRenderer3D& operator=(const GLRenderer3D&) = delete;

    void BeginScene(const Camera3D& camera) override;
    void DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                  const glm::vec4& tint) override;
    void EndScene() override;

    [[nodiscard]] const Renderer3DStats& Stats() const noexcept override { return m_Stats; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

private:
    // 恢复 2D 渲染依赖的设备状态（与 GLDevice::Init 的初始状态逐项一致）。
    // EndScene 的所有路径（含提前返回）都必须调用。
    static void Restore2DState();

    std::unique_ptr<IShader> m_Shader;
    std::shared_ptr<ITexture> m_WhiteTexture;

    glm::mat4 m_ViewProjection{1.0f};
    Renderer3DStats m_Stats;
    bool m_Valid = false;
    bool m_InScene = false;
};

GLRenderer3D::GLRenderer3D(const ShaderSource& meshShader) {
    m_Shader = gl::CreateShader(meshShader);
    if (!m_Shader) {
        GS_LOG_ERROR("Renderer3D: 网格着色器创建失败");
        return;
    }

    m_WhiteTexture = CreateWhiteTexture();
    if (!m_WhiteTexture) {
        GS_LOG_ERROR("Renderer3D: 1x1 白纹理创建失败");
        m_Shader.reset();
        return;
    }

    m_Shader->Bind();
    m_Shader->SetInt("u_Texture", 0);   // 纹理单元 0，与 DrawMesh 的 Bind(0) 对应
    m_Shader->Unbind();

    m_Valid = true;
    GS_LOG_INFO("Renderer3D 已就绪 | 深度测试 + 单方向光 Lambert | 顶点 {} 字节",
                sizeof(MeshVertex));
}

GLRenderer3D::~GLRenderer3D() {
    // 资源由各包装类析构负责删除；顺序：白纹理 → 着色器。
    m_WhiteTexture.reset();
    m_Shader.reset();
}

void GLRenderer3D::Restore2DState() {
    // GLDevice::Init / GLRenderer2D 依赖的状态：
    //   深度测试关、深度写开、混合开且 SRC_ALPHA/ONE_MINUS_SRC_ALPHA、剔除关。
    // 不碰 viewport（Framebuffer::Bind 已经设置，2D 也不改它）。
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
}

void GLRenderer3D::BeginScene(const Camera3D& camera) {
    if (!m_Valid) {
        return;
    }

    m_ViewProjection = camera.GetViewProjection();
    m_Stats = {};
    m_InScene = true;

    // 3D 绘制状态：深度测试 LESS + 深度写入；不透明阶段关闭混合；不剔除背面。
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
}

void GLRenderer3D::DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint) {
    if (!m_Valid) {
        return;
    }
    if (!m_InScene) {
        if (!g_LoggedNotInScene) {
            g_LoggedNotInScene = true;
            GS_LOG_WARN("Renderer3D: DrawMesh 在 BeginScene/EndScene 之外调用，已忽略");
        }
        return;
    }
    if (!mesh.IsValid() || mesh.VertexArray() == nullptr) {
        if (!g_LoggedInvalidMesh) {
            g_LoggedInvalidMesh = true;
            GS_LOG_WARN("Renderer3D: DrawMesh 收到无效网格，已忽略");
        }
        return;
    }

    const ITexture* resolved = texture != nullptr ? texture : m_WhiteTexture.get();
    if (resolved == nullptr || !resolved->IsValid()) {
        if (!g_LoggedInvalidTexture) {
            g_LoggedInvalidTexture = true;
            GS_LOG_WARN("Renderer3D: DrawMesh 收到无效纹理，已忽略");
        }
        return;
    }

    m_Shader->Bind();
    m_Shader->SetMat4("u_ViewProjection", m_ViewProjection);
    m_Shader->SetMat4("u_Model", model);
    m_Shader->SetVec4("u_Tint", tint);
    m_Shader->SetInt("u_Texture", 0);
    resolved->Bind(0);

    // 属性布局由 Mesh::Create 的 VAO 记录；索引缓冲绑定也是 VAO 状态的一部分。
    mesh.VertexArray()->Bind();
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.IndexCount()), GL_UNSIGNED_INT,
                   nullptr);
    mesh.VertexArray()->Unbind();

    ++m_Stats.drawCalls;
    m_Stats.triangleCount += mesh.IndexCount() / 3;
}

void GLRenderer3D::EndScene() {
    if (!m_Valid) {
        return;
    }
    if (!m_InScene) {
        return;
    }
    m_InScene = false;

    m_Shader->Unbind();
    // 无条件恢复 2D 状态：即使本场景一个网格都没画，BeginScene 改过的状态也要还回去。
    Restore2DState();
    m_ViewProjection = glm::mat4(1.0f);
}

} // namespace

namespace gl {

std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader) {
    auto renderer = std::make_unique<GLRenderer3D>(meshShader);
    if (!renderer->IsValid()) {
        return nullptr;
    }
    return renderer;
}

} // namespace gl

} // namespace gs
