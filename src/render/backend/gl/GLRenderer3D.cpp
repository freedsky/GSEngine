#include "render/Renderer3D.h"

#include "render/backend/gl/GLInternal.h"

#include <glad/glad.h>

#include <cstddef>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "assets/Image.h"
#include "core/Log.h"
#include "render/Buffer.h"
#include "render/Camera3D.h"
#include "render/InstanceBatch.h"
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

static_assert(offsetof(MeshInstance, model) == 0, "MeshInstance.model 必须在偏移 0");
static_assert(offsetof(MeshInstance, tint) == 64, "MeshInstance.tint 必须在偏移 64");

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
    GLRenderer3D(const ShaderSource& meshShader, const ShaderSource* instancedShader);
    ~GLRenderer3D() override;

    GLRenderer3D(const GLRenderer3D&) = delete;
    GLRenderer3D& operator=(const GLRenderer3D&) = delete;

    void BeginScene(const Camera3D& camera) override;
    void DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                  const glm::vec4& tint) override;
    void DrawMeshUV(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                    const glm::vec4& tint, const Rect& uvRect) override;
    void EndScene() override;
    void SetBatching(bool enabled) override;
    [[nodiscard]] bool BatchingEnabled() const noexcept override {
        return m_BatchingEnabled && m_InstancedShader != nullptr;
    }
    void SetAlphaBlend(bool enabled) override { m_AlphaBlend = enabled; }
    void SetDepthWrite(bool enabled) override { m_DepthWrite = enabled; }

    [[nodiscard]] const Renderer3DStats& Stats() const noexcept override { return m_Stats; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

private:
    // 恢复 2D 渲染依赖的设备状态（与 GLDevice::Init 的初始状态逐项一致）。
    // EndScene 的所有路径（含提前返回）都必须调用。
    static void Restore2DState();

    void FlushPending();
    void DrawSingle(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                    const glm::vec4& tint, const Rect& uv);
    void Enqueue(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                 const glm::vec4& tint, const Rect& uv);
    [[nodiscard]] bool DrawInstancedBatch(const Mesh& mesh, const ITexture* texture,
                                          u32 firstInstance, u32 instanceCount);
    // 为某个 Mesh 的 VAO 构建（并缓存）带实例属性的 VAO 变体。返回 nullptr 表示失败。
    IVertexArray* GetInstancedArray(const Mesh& mesh);

    std::unique_ptr<IShader> m_Shader;
    std::unique_ptr<IShader> m_InstancedShader;   // 可选：为空则退回逐物体绘制
    std::shared_ptr<ITexture> m_WhiteTexture;
    std::shared_ptr<IVertexBuffer> m_InstanceBuffer;   // Dynamic：每帧整块上传实例数据

    // key = Mesh 自带 VAO（每个 Mesh 唯一）；value = 带实例属性/实例缓冲引用的变体 VAO。
    // 变体持有缓冲 shared_ptr，Mesh 被释放后仍安全（VAO 变体随之保留到渲染器销毁）。
    std::unordered_map<const IVertexArray*, std::shared_ptr<IVertexArray>> m_InstancedArrays;

    std::vector<PendingMeshDraw> m_Pending;
    u64 m_NextSequence = 0;

    glm::mat4 m_ViewProjection{1.0f};
    Renderer3DStats m_Stats;
    bool m_Valid = false;
    bool m_InScene = false;
    bool m_BatchingEnabled = true;
    bool m_AlphaBlend = false;
    bool m_DepthWrite = true;
    bool m_IsUiShader = false; // ui 着色器才有 u_UvRect，避免在 mesh 着色器上设置触发告警
};

GLRenderer3D::GLRenderer3D(const ShaderSource& meshShader, const ShaderSource* instancedShader) {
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
    m_Shader->SetInt("u_Texture", 0);   // 纹理单元 0，与 DrawSingle 的 Bind(0) 对应
    m_Shader->Unbind();
    m_IsUiShader = (meshShader.name == "ui");

    // 实例化着色器可选：缺省/编译失败只关闭自动合批，逐物体路径不受影响。
    if (instancedShader != nullptr) {
        m_InstancedShader = gl::CreateShader(*instancedShader);
        if (!m_InstancedShader) {
            GS_LOG_WARN("Renderer3D: 实例化着色器编译失败，自动合批关闭（退回逐物体绘制）");
        } else {
            m_InstancedShader->Bind();
            m_InstancedShader->SetInt("u_Texture", 0);
            m_InstancedShader->Unbind();
        }
    }
    if (m_InstancedShader) {
        m_InstanceBuffer = gl::CreateVertexBuffer(BufferUsage::Dynamic);
        if (!m_InstanceBuffer) {
            GS_LOG_WARN("Renderer3D: 实例缓冲创建失败，自动合批关闭（退回逐物体绘制）");
            m_InstancedShader.reset();
        }
    }
    m_BatchingEnabled = m_InstancedShader != nullptr;

    m_Valid = true;
    GS_LOG_INFO("Renderer3D 已就绪 | 深度测试 + 单方向光 Lambert | 顶点 {} 字节 | 自动合批 {}",
                sizeof(MeshVertex),
                m_InstancedShader ? "开（实例化管线）" : "关（逐物体绘制）");
}

GLRenderer3D::~GLRenderer3D() {
    // 顺序：批变体（引用实例/网格缓冲）→ 实例缓冲 → 白纹理 → 着色器。
    m_InstancedArrays.clear();
    m_InstanceBuffer.reset();
    m_WhiteTexture.reset();
    m_InstancedShader.reset();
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

void GLRenderer3D::SetBatching(bool enabled) {
    m_BatchingEnabled = enabled;
}

void GLRenderer3D::BeginScene(const Camera3D& camera) {
    if (!m_Valid) {
        return;
    }

    m_ViewProjection = camera.GetViewProjection();
    m_Stats = {};
    m_Pending.clear();
    m_NextSequence = 0;
    m_InScene = true;

    // 3D 绘制状态：深度测试 LESS；深度写/混合按配置（默认不透明：写深度、关混合）。
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(m_AlphaBlend ? GL_LEQUAL : GL_LESS);
    glDepthMask(m_DepthWrite ? GL_TRUE : GL_FALSE);
    if (m_AlphaBlend) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    } else {
        glDisable(GL_BLEND);
    }
    glDisable(GL_CULL_FACE);
}

void GLRenderer3D::DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f});
}

void GLRenderer3D::DrawMeshUV(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                              const glm::vec4& tint, const Rect& uvRect) {
    Enqueue(mesh, texture, model, tint, uvRect);
}

void GLRenderer3D::Enqueue(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                           const glm::vec4& tint, const Rect& uv) {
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

    // 只入队：真正的绘制在 EndScene 统一分组/合批后提交（M11）。
    PendingMeshDraw pending;
    pending.mesh = &mesh;
    pending.texture = resolved;
    pending.model = model;
    pending.tint = tint;
    pending.uv = uv;
    pending.sequence = ++m_NextSequence;
    m_Pending.push_back(pending);
}

IVertexArray* GLRenderer3D::GetInstancedArray(const Mesh& mesh) {
    const IVertexArray* base = mesh.VertexArray();
    if (base == nullptr) {
        return nullptr;
    }
    if (const auto it = m_InstancedArrays.find(base); it != m_InstancedArrays.end()) {
        return it->second.get();
    }
    auto variant = gl::CreateVertexArray();
    if (!variant) {
        GS_LOG_ERROR("Renderer3D: 实例化 VAO 变体创建失败");
        return nullptr;
    }
    const auto vertexBuffer = base->VertexBuffer();
    const auto indexBuffer = base->IndexBuffer();
    if (!vertexBuffer || !indexBuffer) {
        GS_LOG_ERROR("Renderer3D: 网格缺少顶点/索引缓冲，无法创建实例化 VAO 变体");
        return nullptr;
    }
    variant->SetVertexBuffer(vertexBuffer);
    variant->SetIndexBuffer(indexBuffer);
    for (const VertexAttribute& attribute : base->Attributes()) {
        variant->AddAttribute(attribute.location, attribute.type, attribute.normalized,
                              attribute.stride, attribute.offset);
    }
    variant->SetInstanceBuffer(m_InstanceBuffer);
    const u32 stride = static_cast<u32>(sizeof(MeshInstance));
    const std::size_t modelOffset = offsetof(MeshInstance, model);
    variant->AddInstanceAttribute(kMeshInstanceModelLocation + 0, ShaderDataType::Float4, false,
                                  stride, modelOffset + 0);
    variant->AddInstanceAttribute(kMeshInstanceModelLocation + 1, ShaderDataType::Float4, false,
                                  stride, modelOffset + 16);
    variant->AddInstanceAttribute(kMeshInstanceModelLocation + 2, ShaderDataType::Float4, false,
                                  stride, modelOffset + 32);
    variant->AddInstanceAttribute(kMeshInstanceModelLocation + 3, ShaderDataType::Float4, false,
                                  stride, modelOffset + 48);
    variant->AddInstanceAttribute(kMeshInstanceTintLocation, ShaderDataType::Float4, false, stride,
                                  offsetof(MeshInstance, tint));

    IVertexArray* raw = variant.get();
    m_InstancedArrays.emplace(base, std::move(variant));
    return raw;
}

void GLRenderer3D::DrawSingle(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                              const glm::vec4& tint, const Rect& uv) {
    if (!mesh.IsValid() || mesh.VertexArray() == nullptr || texture == nullptr) {
        return;
    }
    m_Shader->Bind();
    m_Shader->SetMat4("u_ViewProjection", m_ViewProjection);
    m_Shader->SetMat4("u_Model", model);
    m_Shader->SetVec4("u_Tint", tint);
    if (m_IsUiShader) {
        m_Shader->SetVec4("u_UvRect", glm::vec4{uv.x, uv.y, uv.width, uv.height});
    }
    m_Shader->SetInt("u_Texture", 0);
    texture->Bind(0);

    // 属性布局由 Mesh::Create 的 VAO 记录；索引缓冲绑定也是 VAO 状态的一部分。
    mesh.VertexArray()->Bind();
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.IndexCount()), GL_UNSIGNED_INT,
                   nullptr);
    mesh.VertexArray()->Unbind();

    ++m_Stats.drawCalls;
    ++m_Stats.instancesDrawn;
    m_Stats.triangleCount += mesh.IndexCount() / 3;
}

bool GLRenderer3D::DrawInstancedBatch(const Mesh& mesh, const ITexture* texture,
                                      u32 firstInstance, u32 instanceCount) {
    IVertexArray* variant = GetInstancedArray(mesh);
    if (variant == nullptr || texture == nullptr) {
        return false;
    }
    m_InstancedShader->Bind();
    m_InstancedShader->SetMat4("u_ViewProjection", m_ViewProjection);
    m_InstancedShader->SetInt("u_Texture", 0);
    texture->Bind(0);

    variant->DrawInstanced(instanceCount, firstInstance);

    ++m_Stats.drawCalls;
    ++m_Stats.instancedDraws;
    m_Stats.instancesDrawn += instanceCount;
    m_Stats.triangleCount += mesh.IndexCount() / 3 * instanceCount;
    return true;
}

void GLRenderer3D::FlushPending() {
    std::vector<PendingMeshDraw> draws = std::move(m_Pending);
    m_Pending.clear();
    if (draws.empty()) {
        m_Stats.savedDraws = 0;
        return;
    }
    m_Stats.submittedDraws = draws.size();

    // UI 着色器带逐字形子 UV，实例化着色器没有该 uniform，强制走逐物体路径（与 VK 一致）。
    const bool canBatch = m_BatchingEnabled && m_InstancedShader != nullptr &&
                          m_InstanceBuffer != nullptr && !m_IsUiShader;
    if (!canBatch) {
        for (const PendingMeshDraw& draw : draws) {
            DrawSingle(*draw.mesh, draw.texture, draw.model, draw.tint, draw.uv);
        }
        m_Stats.savedDraws = m_Stats.submittedDraws > m_Stats.drawCalls
                                 ? m_Stats.submittedDraws - m_Stats.drawCalls
                                 : 0;
        return;
    }

    BatchBuildResult built = MeshBatchBuilder::Build(std::move(draws));

    // 扁平化上传布局在公共层算一次（GL / VK 共用），避免两后端各写一份导致漂移；
    // GL 用 firstInstanceByBatch 偏移实例属性指针。
    const InstanceUploadPlan plan = MeshBatchBuilder::BuildUploadPlan(built);

    bool uploaded = false;
    if (!plan.instances.empty()) {
        const std::size_t bytes = plan.instances.size() * sizeof(MeshInstance);
        m_InstanceBuffer->SetData(plan.instances.data(), bytes);
        uploaded = m_InstanceBuffer->Size() == bytes;
        if (!uploaded) {
            GS_LOG_WARN("Renderer3D: 实例缓冲上传失败（{} 字节），本次退回逐物体绘制", bytes);
        }
    }

    for (std::size_t i = 0; i < built.batches.size(); ++i) {
        const MeshBatch& batch = built.batches[i];
        if (batch.mesh == nullptr || batch.instances.empty()) {
            continue;
        }
        if (batch.instances.size() >= 2 && uploaded &&
            DrawInstancedBatch(*batch.mesh, batch.texture, plan.firstInstanceByBatch[i],
                               static_cast<u32>(batch.instances.size()))) {
            continue;
        }
        // 单实例批或实例化路径不可用：走原逐物体管线（画面与合批前完全一致）。
        for (const MeshInstance& instance : batch.instances) {
            DrawSingle(*batch.mesh, batch.texture, instance.model, instance.tint,
                       Rect{0.0f, 0.0f, 1.0f, 1.0f});
        }
    }
    m_Stats.savedDraws = m_Stats.submittedDraws > m_Stats.drawCalls
                             ? m_Stats.submittedDraws - m_Stats.drawCalls
                             : 0;
}

void GLRenderer3D::EndScene() {
    if (!m_Valid) {
        return;
    }
    if (!m_InScene) {
        return;
    }
    m_InScene = false;

    FlushPending();

    m_Shader->Unbind();
    if (m_InstancedShader) {
        m_InstancedShader->Unbind();
    }
    // 无条件恢复 2D 状态：即使本场景一个网格都没画，BeginScene 改过的状态也要还回去。
    Restore2DState();
    m_ViewProjection = glm::mat4(1.0f);
}

} // namespace

namespace gl {

std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader,
                                              const ShaderSource* instancedShader) {
    auto renderer = std::make_unique<GLRenderer3D>(meshShader, instancedShader);
    if (!renderer->IsValid()) {
        return nullptr;
    }
    return renderer;
}

} // namespace gl

} // namespace gs
