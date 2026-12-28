#include "render/Renderer3D.h"

#include "render/backend/gl/GLInternal.h"

#include <glad/glad.h>

#include <algorithm>
#include <array>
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
#include "render/LightData.h"
#include "render/LightSelection.h"
#include "render/Mesh.h"
#include "render/PostProcess.h"
#include "render/RenderQueue.h"
#include "render/Shader.h"
#include "render/Texture.h"
#include "render/UniformBuffer.h"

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

// 把选光下标打包进两个 vec4 uniform：sel0 = 下标[0..3]，sel1 = 下标[4..6] + 数量(.w)。
void ApplyLightSelectionUniforms(IShader& shader, const LightSelection& selection) {
    const auto index = [&selection](u32 slot) -> float {
        return slot < selection.count ? static_cast<float>(selection.indices[slot]) : 0.0f;
    };
    const glm::vec4 sel0{index(0), index(1), index(2), index(3)};
    const glm::vec4 sel1{index(4), index(5), index(6), static_cast<float>(selection.count)};
    shader.SetVec4("u_LightSel0", sel0);
    shader.SetVec4("u_LightSel1", sel1);
}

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
    GLRenderer3D(const ShaderSource& meshShader, const ShaderSource* instancedShader,
                 const ShaderSource* shadowDepthShader = nullptr,
                 const ShaderSource* shadowDebugShader = nullptr,
                 const Renderer3DPostShaders* postShaders = nullptr);
    ~GLRenderer3D() override;

    GLRenderer3D(const GLRenderer3D&) = delete;
    GLRenderer3D& operator=(const GLRenderer3D&) = delete;

    void BeginScene(const Camera3D& camera) override;
    void DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                  const glm::vec4& tint) override;
    void DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                  const glm::vec4& tint, const MaterialDesc& material) override;
    void DrawMeshUV(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                    const glm::vec4& tint, const Rect& uvRect) override;
    void DrawMeshUnlit(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                       const glm::vec4& tint) override;
    void DrawMeshUnlit(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                       const glm::vec4& tint, const MaterialDesc& material) override;
    void EndScene() override;
    void SetBatching(bool enabled) override;
    [[nodiscard]] bool BatchingEnabled() const noexcept override {
        return m_BatchingEnabled && m_InstancedShader != nullptr;
    }
    void SetMaterial(const MaterialDesc& material) override { m_Material = material; }
    // UI 3D 兼容开关：直接改写当前材质的混合模式 / 深度写入。
    void SetAlphaBlend(bool enabled) override {
        m_Material.state.blend = enabled ? BlendMode::AlphaBlend : BlendMode::Opaque;
    }
    void SetDepthWrite(bool enabled) override { m_Material.state.depthWrite = enabled; }
    void SetLightStack(const LightStack& stack) override { m_LightStack = stack; }
    [[nodiscard]] u32 MaxLightsPerObject() const noexcept override { return kGlMaxLightsPerObject; }
    void SetLightBudget(u32 maxLights) override { m_LightBudgetOverride = maxLights; }
    [[nodiscard]] u32 LightBudget() const noexcept override {
        const u32 cap = MaxLightsPerObject();
        if (m_LightBudgetOverride == 0) {
            return cap;
        }
        return std::clamp(m_LightBudgetOverride, 1u, cap);
    }

    [[nodiscard]] const Renderer3DStats& Stats() const noexcept override { return m_Stats; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }
    void SetDebugShadowView(bool enabled) override { m_DebugShadowView = enabled; }
    void SetPostChain(const PostChainDesc& desc) override { m_PostDesc = desc; }
    // M15.6 渲染调试视图档位（Lit / Normals / Depth / ShadowCascades / LightRanges / Overdraw）。
    void SetRenderDebugView(RenderDebugView view) override {
        m_DebugView = NormalizeRenderDebugView(view);
    }
    [[nodiscard]] RenderDebugView DebugView() const noexcept override { return m_DebugView; }

private:
    static constexpr u32 kGlMaxLightsPerObject = 3; // GL 后端固定 K=3（方案 §1.2）

    // ---- M15.5 HDR + 后处理链 ----
    // 后处理着色器下标（与 Renderer3DPostShaders 字段一一对应）。
    enum PostShaderIndex : int {
        kPostPrefilter = 0,
        kPostDown,
        kPostUp,
        kPostCombine,
        kPostTonemap,
        kPostGrading,
        kPostFxaa,
        kPostPresent,
        kPostShaderCount,
    };
    struct PostFramebuffer {
        GLuint fbo = 0;
        GLuint texture = 0;
        int width = 0;
        int height = 0;
    };
    struct PostMsaaBuffer {
        GLuint fbo = 0;
        GLuint colorRbo = 0;
        GLuint depthRbo = 0;
        int width = 0;
        int height = 0;
        int samples = 0;
    };
    void CreatePostShaders(const Renderer3DPostShaders* postShaders);
    void DestroyPostResources();
    [[nodiscard]] bool CreatePostTarget(PostFramebuffer& target, int width, int height);
    [[nodiscard]] bool EnsurePostTargets(int width, int height, int samples);
    void FinishPostChain();
    // 恢复 2D 渲染依赖的设备状态（与 GLDevice::Init 的初始状态逐项一致）。
    // EndScene 的所有路径（含提前返回）都必须调用。
    static void Restore2DState();

    // ---- M15.6 渲染调试视图 + 逐 pass GPU 计时（GL_TIME_ELAPSED，双槽异步读回）----
    static constexpr u32 kTimingSlots = 2;
    static constexpr u32 kTimedPasses = 3; // 0 阴影 / 1 场景 / 2 后处理
    void CreateTimingQueries();
    void DestroyTimingQueries();
    void BeginPassTimer(u32 pass);
    void EndPassTimer(u32 pass);
    void CollectPassTimings(u32 slot);
    [[nodiscard]] MaterialDesc DebugAdjustedMaterial(const MaterialDesc& material) const;

    void CreateShadowResources();
    void DrawShadowPass();
    void DrawDebugShadowView();
    void DestroyShadowResources();
    void ApplyPipelineState(const MaterialDesc& material);
    void ApplyScene3DState() { ApplyPipelineState(m_Material); }
    void FlushPending();
    void DrawSingle(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                    const glm::vec4& tint, const Rect& uv, bool receiveLight,
                    const LightSelection& selection, const MaterialDesc& material);
    void Enqueue(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                 const glm::vec4& tint, const Rect& uv, bool receiveLight,
                 const MaterialDesc& material);
    [[nodiscard]] bool DrawInstancedBatch(const Mesh& mesh, const ITexture* texture,
                                          u32 firstInstance, u32 instanceCount,
                                          const LightSelection& selection);
    void ComputeSelections(std::vector<PendingMeshDraw>& draws) const;
    // 为某个 Mesh 的 VAO 构建（并缓存）带实例属性的 VAO 变体。返回 nullptr 表示失败。
    IVertexArray* GetInstancedArray(const Mesh& mesh);

    std::unique_ptr<IShader> m_Shader;
    std::unique_ptr<IShader> m_InstancedShader;   // 可选：为空则退回逐物体绘制
    std::shared_ptr<ITexture> m_WhiteTexture;
    std::shared_ptr<IVertexBuffer> m_InstanceBuffer;   // Dynamic：每帧整块上传实例数据
    std::shared_ptr<IUniformBuffer> m_LightingUbo;     // 每帧光照/环境/雾（binding 1）

    // ---- M15.3 阴影 ----
    std::unique_ptr<IShader> m_ShadowDepthShader;      // 深度预通道（shadowdepth）
    std::unique_ptr<IShader> m_ShadowDebugShader;      // 四象限调试视图（shadowdebug）
    std::shared_ptr<ITexture> m_CascadeShadowTexture;  // 4 层 2048² Depth32F 级联图
    std::shared_ptr<ITexture> m_SpotShadowTexture;     // 8 层 512² Depth32F 聚光图集
    GLuint m_ShadowFbo = 0;                            // depth-only FBO（逐层挂层视图）
    GLuint m_ShadowDebugVao = 0;                       // 空 VAO（gl_VertexID 全屏四边形）
    bool m_DebugShadowView = false;

    // key = Mesh 自带 VAO（每个 Mesh 唯一）；value = 带实例属性/实例缓冲引用的变体 VAO。
    // 变体持有缓冲 shared_ptr，Mesh 被释放后仍安全（VAO 变体随之保留到渲染器销毁）。
    std::unordered_map<const IVertexArray*, std::shared_ptr<IVertexArray>> m_InstancedArrays;

    std::vector<PendingMeshDraw> m_Pending;
    u64 m_NextSequence = 0;

    glm::mat4 m_ViewProjection{1.0f};
    glm::mat4 m_View{1.0f};   // M15.4：半透明队列按视空间深度排序用
    glm::vec3 m_CameraPosition{0.0f};
    LightStack m_LightStack = MakeLegacyLightStack();
    // M15.4：当前材质（SetMaterial 设置；4 参 DrawMesh 使用）。GL 直接逐 draw 设置状态机。
    MaterialDesc m_Material;
    Renderer3DStats m_Stats;
    u32 m_LightBudgetOverride = 0;
    bool m_Valid = false;
    // ---- M15.6 渲染调试视图 + GPU 计时状态 ----
    RenderDebugView m_DebugView = RenderDebugView::Lit;        // 调用方配置
    RenderDebugView m_ActiveDebugView = RenderDebugView::Lit;  // 本帧生效（UI 渲染器恒为 Lit）
    GLuint m_TimeQueries[kTimingSlots][kTimedPasses]{};        // GL_TIME_ELAPSED 查询对象
    bool m_TimingUsed[kTimingSlots][kTimedPasses]{};
    u32 m_TimingSlot = 0;
    bool m_TimingReady = false;
    float m_LastPassMs[kTimedPasses] = {0.0f, 0.0f, 0.0f};
    bool m_InScene = false;
    bool m_BatchingEnabled = true;
    bool m_IsUiShader = false; // ui 着色器才有 u_UvRect，避免在 mesh 着色器上设置触发告警

    // ---- M15.5 HDR + 后处理链状态 ----
    PostChainDesc m_PostDesc;                              // 调用方配置（默认 enabled=false）
    std::array<std::unique_ptr<IShader>, kPostShaderCount> m_PostShaders{};
    bool m_PostReady = false;                              // 8 个后处理着色器全部就绪
    bool m_PostActive = false;                             // 本帧是否走 HDR 链
    GLuint m_PostVao = 0;                                  // 空 VAO（gl_VertexID 全屏三角）
    PostFramebuffer m_HdrTarget;                           // RGBA16F 颜色 + 深度（MSAA=1 直接渲染 / MSAA>1 的 resolve 目标）
    GLuint m_HdrDepthRbo = 0;
    PostMsaaBuffer m_HdrMsaa;                              // 多重采样颜色/深度 renderbuffer（MSAA>1）
    PostFramebuffer m_PostPing;                            // 链乒乓目标（RGBA16F）
    PostFramebuffer m_PostPong;
    std::array<PostFramebuffer, kBloomLevels> m_BloomDown{}; // 1/2..1/16
    std::array<PostFramebuffer, kBloomUpLevels> m_BloomUp{}; // 1/2..1/8
    int m_PostWidth = 0;
    int m_PostHeight = 0;
    int m_PostSamples = 1;
    GLint m_PostSavedFbo = 0;                              // 调用方 FBO（present 写回目标）
    GLint m_PostSavedViewport[4] = {0, 0, 0, 0};
    float m_PostSavedClear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};


// ============================================================================
// M15.5 HDR + 后处理链（GL）
// ============================================================================

void GLRenderer3D::CreatePostShaders(const Renderer3DPostShaders* postShaders) {
    if (postShaders == nullptr) {
        return;
    }
    const ShaderSource* sources[kPostShaderCount] = {
        postShaders->prefilter, postShaders->down,    postShaders->up,      postShaders->combine,
        postShaders->tonemap,   postShaders->grading, postShaders->fxaa,    postShaders->present,
    };
    for (int i = 0; i < kPostShaderCount; ++i) {
        if (sources[i] == nullptr) {
            GS_LOG_WARN("Renderer3D(GL): 后处理着色器缺失（槽 {}），HDR 后处理链关闭", i);
            return;
        }
        m_PostShaders[static_cast<std::size_t>(i)] = gl::CreateShader(*sources[i]);
        if (!m_PostShaders[static_cast<std::size_t>(i)]) {
            GS_LOG_WARN("Renderer3D(GL): 后处理着色器 '{}' 编译失败，HDR 后处理链关闭",
                        sources[i]->name);
            for (auto& shader : m_PostShaders) {
                shader.reset();
            }
            return;
        }
    }
    // 采样器绑定：u_TexA = unit0（全部）；u_TexB = unit1（仅 up / combine 双输入）。
    for (int i = 0; i < kPostShaderCount; ++i) {
        IShader& shader = *m_PostShaders[static_cast<std::size_t>(i)];
        shader.Bind();
        shader.SetInt("u_TexA", 0);
        if (i == kPostUp || i == kPostCombine) {
            shader.SetInt("u_TexB", 1);
        }
        shader.Unbind();
    }
    m_PostReady = true;
}

void GLRenderer3D::DestroyPostResources() {
    const auto release = [](PostFramebuffer& target) {
        if (target.fbo != 0) {
            glDeleteFramebuffers(1, &target.fbo);
            target.fbo = 0;
        }
        if (target.texture != 0) {
            glDeleteTextures(1, &target.texture);
            target.texture = 0;
        }
        target.width = 0;
        target.height = 0;
    };
    release(m_HdrTarget);
    if (m_HdrDepthRbo != 0) {
        glDeleteRenderbuffers(1, &m_HdrDepthRbo);
        m_HdrDepthRbo = 0;
    }
    if (m_HdrMsaa.fbo != 0) {
        glDeleteFramebuffers(1, &m_HdrMsaa.fbo);
        m_HdrMsaa.fbo = 0;
    }
    if (m_HdrMsaa.colorRbo != 0) {
        glDeleteRenderbuffers(1, &m_HdrMsaa.colorRbo);
        m_HdrMsaa.colorRbo = 0;
    }
    if (m_HdrMsaa.depthRbo != 0) {
        glDeleteRenderbuffers(1, &m_HdrMsaa.depthRbo);
        m_HdrMsaa.depthRbo = 0;
    }
    m_HdrMsaa.width = 0;
    m_HdrMsaa.height = 0;
    m_HdrMsaa.samples = 0;
    release(m_PostPing);
    release(m_PostPong);
    for (auto& target : m_BloomDown) {
        release(target);
    }
    for (auto& target : m_BloomUp) {
        release(target);
    }
    if (m_PostVao != 0) {
        glDeleteVertexArrays(1, &m_PostVao);
        m_PostVao = 0;
    }
    m_PostWidth = 0;
    m_PostHeight = 0;
    m_PostSamples = 1;
}

bool GLRenderer3D::CreatePostTarget(PostFramebuffer& target, int width, int height) {
    glGenTextures(1, &target.texture);
    glBindTexture(GL_TEXTURE_2D, target.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &target.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    target.width = width;
    target.height = height;
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        GS_LOG_ERROR("Renderer3D(GL): 后处理目标 FBO 不完整 ({}x{}, status=0x{:X})", width, height,
                     static_cast<u32>(status));
        return false;
    }
    return true;
}

bool GLRenderer3D::EnsurePostTargets(int width, int height, int samples) {
    samples = NormalizeMsaaSamples(samples);
    if (m_PostVao != 0 && m_HdrTarget.texture != 0 && m_PostWidth == width &&
        m_PostHeight == height && m_PostSamples == samples) {
        return true;
    }
    // 重建期间会临时绑定各 FBO：进入前记住调用方绑定，所有返回路径都恢复。
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);

    DestroyPostResources();
    glGenVertexArrays(1, &m_PostVao);
    bool ok = CreatePostTarget(m_HdrTarget, width, height);
    if (ok) {
        // HDR 场景目标：颜色纹理 + 深度 renderbuffer（MSAA=1 直接渲染用）。
        glGenRenderbuffers(1, &m_HdrDepthRbo);
        glBindRenderbuffer(GL_RENDERBUFFER, m_HdrDepthRbo);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
        glBindFramebuffer(GL_FRAMEBUFFER, m_HdrTarget.fbo);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                                  m_HdrDepthRbo);
        const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            GS_LOG_ERROR("Renderer3D(GL): HDR 场景目标 FBO 不完整 ({}x{}, status=0x{:X})", width,
                         height, static_cast<u32>(status));
            ok = false;
        }
    }
    if (ok && samples > 1) {
        glGenFramebuffers(1, &m_HdrMsaa.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, m_HdrMsaa.fbo);
        glGenRenderbuffers(1, &m_HdrMsaa.colorRbo);
        glBindRenderbuffer(GL_RENDERBUFFER, m_HdrMsaa.colorRbo);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA16F, width, height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER,
                                  m_HdrMsaa.colorRbo);
        glGenRenderbuffers(1, &m_HdrMsaa.depthRbo);
        glBindRenderbuffer(GL_RENDERBUFFER, m_HdrMsaa.depthRbo);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, width,
                                         height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                                  m_HdrMsaa.depthRbo);
        const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        m_HdrMsaa.width = width;
        m_HdrMsaa.height = height;
        m_HdrMsaa.samples = samples;
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            GS_LOG_ERROR("Renderer3D(GL): MSAA 场景目标 FBO 不完整 ({}x{}, {}x, status=0x{:X})",
                         width, height, samples, static_cast<u32>(status));
            ok = false;
        }
    }
    if (ok) {
        ok = CreatePostTarget(m_PostPing, width, height);
    }
    if (ok) {
        ok = CreatePostTarget(m_PostPong, width, height);
    }
    for (u32 i = 0; ok && i < kBloomLevels; ++i) {
        ok = CreatePostTarget(m_BloomDown[i], BloomLevelExtent(width, i),
                              BloomLevelExtent(height, i));
    }
    for (u32 i = 0; ok && i < kBloomUpLevels; ++i) {
        ok = CreatePostTarget(m_BloomUp[i], BloomLevelExtent(width, i),
                              BloomLevelExtent(height, i));
    }
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    if (!ok) {
        DestroyPostResources();
        return false;
    }
    m_PostWidth = width;
    m_PostHeight = height;
    m_PostSamples = samples;
    return true;
}

void GLRenderer3D::FinishPostChain() {
    if (m_PostVao == 0 || m_HdrTarget.texture == 0 || !m_PostReady) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(m_PostSavedFbo));
        glViewport(m_PostSavedViewport[0], m_PostSavedViewport[1], m_PostSavedViewport[2],
                   m_PostSavedViewport[3]);
        return;
    }
    // 1) MSAA resolve：多重采样颜色 → m_HdrTarget（RGBA16F 单采样可采样纹理）。
    if (m_PostSamples > 1) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_HdrMsaa.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_HdrTarget.fbo);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, 0, m_PostWidth, m_PostHeight, 0, 0, m_PostWidth, m_PostHeight,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, m_HdrTarget.fbo);
    }
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    const PostChainDesc desc = SanitizePostChain(m_PostDesc);
    const PostChainPlan plan = BuildPostChainPlan(desc);
    GLuint current = m_HdrTarget.texture;
    const auto nextTarget = [&]() -> PostFramebuffer& {
        return current == m_PostPing.texture ? m_PostPong : m_PostPing;
    };
    // 通用全屏 pass：调用前 shader 已 Bind 且 uniform 已设置；这里只切目标/纹理并提交全屏三角。
    const auto drawPass = [&](int shaderIndex, PostFramebuffer& dst, GLuint srcA, GLuint srcB) {
        m_PostShaders[static_cast<std::size_t>(shaderIndex)]->Bind();
        glBindFramebuffer(GL_FRAMEBUFFER, dst.fbo);
        glViewport(0, 0, dst.width, dst.height);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, srcA);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, srcB != 0 ? srcB : srcA);
        glActiveTexture(GL_TEXTURE0);
        glBindVertexArray(m_PostVao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        ++m_Stats.postPasses;
    };

    for (u32 step = 0; step < plan.count; ++step) {
        switch (plan.steps[step]) {
            case PostEffectType::Bloom: {
                // prefilter：current（全分辨率）→ D0（1/2）
                IShader& prefilter = *m_PostShaders[kPostPrefilter];
                prefilter.Bind();
                prefilter.SetVec2("u_TexelSize",
                                  glm::vec2{1.0f / static_cast<float>(m_PostWidth),
                                            1.0f / static_cast<float>(m_PostHeight)});
                prefilter.SetFloat("u_Threshold", desc.bloom.threshold);
                prefilter.SetFloat("u_Knee", desc.bloom.softKnee);
                drawPass(kPostPrefilter, m_BloomDown[0], current, 0);

                // down：D[i-1] → D[i]
                for (u32 level = 1; level < kBloomLevels; ++level) {
                    const PostFramebuffer& src = m_BloomDown[level - 1];
                    IShader& down = *m_PostShaders[kPostDown];
                    down.Bind();
                    down.SetVec2("u_TexelSize",
                                 glm::vec2{1.0f / static_cast<float>(src.width),
                                           1.0f / static_cast<float>(src.height)});
                    drawPass(kPostDown, m_BloomDown[level], src.texture, 0);
                }
                // up：U[i] = D[i] + 帐篷上采样(下一级)，i = 2,1,0
                for (int level = static_cast<int>(kBloomUpLevels) - 1; level >= 0; --level) {
                    PostFramebuffer& dst = m_BloomUp[static_cast<std::size_t>(level)];
                    const PostFramebuffer& largerDown =
                        m_BloomDown[static_cast<std::size_t>(level)];
                    const GLuint smaller =
                        (static_cast<u32>(level) + 1 == kBloomUpLevels)
                            ? m_BloomDown[kBloomLevels - 1].texture
                            : m_BloomUp[static_cast<std::size_t>(level) + 1].texture;
                    IShader& up = *m_PostShaders[kPostUp];
                    up.Bind();
                    up.SetVec2("u_TexelSize", glm::vec2{1.0f / static_cast<float>(dst.width),
                                                        1.0f / static_cast<float>(dst.height)});
                    drawPass(kPostUp, dst, largerDown.texture, smaller);
                }
                // combine：dst = current + U0 * intensity
                {
                    PostFramebuffer& dst = nextTarget();
                    IShader& combine = *m_PostShaders[kPostCombine];
                    combine.Bind();
                    combine.SetFloat("u_Intensity", desc.bloom.intensity);
                    drawPass(kPostCombine, dst, current, m_BloomUp[0].texture);
                    current = dst.texture;
                }
                break;
            }
            case PostEffectType::Tonemap: {
                PostFramebuffer& dst = nextTarget();
                IShader& tonemap = *m_PostShaders[kPostTonemap];
                tonemap.Bind();
                tonemap.SetFloat("u_Exposure", desc.tonemap.exposure);
                drawPass(kPostTonemap, dst, current, 0);
                current = dst.texture;
                break;
            }
            case PostEffectType::ColorGrading: {
                PostFramebuffer& dst = nextTarget();
                IShader& grading = *m_PostShaders[kPostGrading];
                grading.Bind();
                grading.SetVec3("u_Lift", desc.grading.lift);
                grading.SetVec3("u_Gamma", desc.grading.gamma);
                grading.SetVec3("u_Gain", desc.grading.gain);
                grading.SetFloat("u_VignetteIntensity", desc.grading.vignetteIntensity);
                grading.SetFloat("u_VignetteSoftness", desc.grading.vignetteSoftness);
                drawPass(kPostGrading, dst, current, 0);
                current = dst.texture;
                break;
            }
            case PostEffectType::FXAA: {
                PostFramebuffer& dst = nextTarget();
                IShader& fxaa = *m_PostShaders[kPostFxaa];
                fxaa.Bind();
                fxaa.SetVec2("u_TexelSize",
                             glm::vec2{1.0f / static_cast<float>(m_PostWidth),
                                       1.0f / static_cast<float>(m_PostHeight)});
                fxaa.SetFloat("u_EdgeThreshold", desc.fxaa.edgeThreshold);
                drawPass(kPostFxaa, dst, current, 0);
                current = dst.texture;
                break;
            }
        }
    }

    // 2) 末尾 present：LDR 结果写回调用方 FBO（视口恢复到 BeginScene 前）。
    {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(m_PostSavedFbo));
        glViewport(m_PostSavedViewport[0], m_PostSavedViewport[1], m_PostSavedViewport[2],
                   m_PostSavedViewport[3]);
        IShader& present = *m_PostShaders[kPostPresent];
        present.Bind();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, current);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, current);
        glActiveTexture(GL_TEXTURE0);
        glBindVertexArray(m_PostVao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        ++m_Stats.postPasses;
    }

    // 3) 收尾：解绑纹理/VAO/程序，深度写恢复（2D 状态由 EndScene 的 Restore2DState 设置）。
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindVertexArray(0);
    m_PostShaders[kPostPresent]->Unbind();
    glDepthMask(GL_TRUE);
}

GLRenderer3D::GLRenderer3D(const ShaderSource& meshShader, const ShaderSource* instancedShader,
                           const ShaderSource* shadowDepthShader,
                           const ShaderSource* shadowDebugShader,
                           const Renderer3DPostShaders* postShaders) {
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
    if (!m_IsUiShader) {
        // 阴影采样器纹理单元：级联 unit1 / 聚光 unit2（BeginScene 绑定 GL_TEXTURE_2D_ARRAY）。
        // M17.4：权重层贴图 unit3..5（u_Layer1..3），默认关闭分层。
        m_Shader->Bind();
        m_Shader->SetInt("u_ShadowCascade", 1);
        m_Shader->SetInt("u_ShadowSpot", 2);
        m_Shader->SetInt("u_Layer1", 3);
        m_Shader->SetInt("u_Layer2", 4);
        m_Shader->SetInt("u_Layer3", 5);
        m_Shader->SetFloat("u_Layered", 0.0f);
        m_Shader->SetVec4("u_LayerUvScale", glm::vec4{1.0f, 1.0f, 1.0f, 1.0f});
        m_Shader->Unbind();
    }

    // 光照 UBO（M15.1）：非 UI 网格着色器读 LightingBlock；创建失败保留兼容路径。
    if (!m_IsUiShader) {
        m_LightingUbo = CreateUniformBuffer(static_cast<u32>(sizeof(LightingUboData)),
                                            BufferUsage::Dynamic);
        if (!m_LightingUbo) {
            GS_LOG_WARN("Renderer3D(GL): 光照 UBO 创建失败，光照栈路径不可用（回退兼容默认光）");
        } else {
            m_Shader->Bind();
            m_Shader->SetUniformBlock("LightingBlock", kLightingUniformBinding);
            m_Shader->Unbind();
        }
    }

    // 实例化着色器可选：缺省/编译失败只关闭自动合批，逐物体路径不受影响。
    if (instancedShader != nullptr) {
        m_InstancedShader = gl::CreateShader(*instancedShader);
        if (!m_InstancedShader) {
            GS_LOG_WARN("Renderer3D: 实例化着色器编译失败，自动合批关闭（退回逐物体绘制）");
        } else {
            m_InstancedShader->Bind();
            m_InstancedShader->SetInt("u_Texture", 0);
            if (!m_IsUiShader) {
                m_InstancedShader->SetUniformBlock("LightingBlock", kLightingUniformBinding);
                m_InstancedShader->SetInt("u_ShadowCascade", 1);
                m_InstancedShader->SetInt("u_ShadowSpot", 2);
            }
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

    // M15.3：阴影着色器与深度目标（仅场景网格渲染器；UI/无 shadowDepth 时关闭阴影）。
    if (!m_IsUiShader && shadowDepthShader != nullptr) {
        m_ShadowDepthShader = gl::CreateShader(*shadowDepthShader);
        if (!m_ShadowDepthShader) {
            GS_LOG_WARN("Renderer3D: 阴影深度着色器编译失败，阴影关闭");
        }
        if (shadowDebugShader != nullptr) {
            m_ShadowDebugShader = gl::CreateShader(*shadowDebugShader);
            if (!m_ShadowDebugShader) {
                GS_LOG_WARN("Renderer3D: 阴影调试着色器编译失败，阴影调试视图关闭");
            }
        }
        if (m_ShadowDepthShader) {
            CreateShadowResources();
        }
    }

    // M15.5：后处理链着色器（仅场景网格渲染器；UI 着色器不需要；任一缺失只关闭链）。
    if (!m_IsUiShader && postShaders != nullptr) {
        CreatePostShaders(postShaders);
    }

    // M15.6：逐 pass GPU 计时查询（仅场景渲染器；失败只关闭计时不影响画面）。
    CreateTimingQueries();

    m_Valid = true;
    GS_LOG_INFO("Renderer3D 已就绪 | 深度测试 + 多光源 Lambert（太阳 + 每物体 K={}） | 顶点 {} 字节 | 自动合批 {} | HDR 后处理链 {}",
                MaxLightsPerObject(),
                sizeof(MeshVertex),
                m_InstancedShader ? "开（实例化管线）" : "关（逐物体绘制）",
                m_PostReady ? "就绪（可选开关）" : "关闭");
}

GLRenderer3D::~GLRenderer3D() {
    // 顺序：批变体（引用实例/网格缓冲）→ 实例缓冲 → 白纹理 → 后处理资源/着色器 → 阴影资源 → 着色器。
    m_InstancedArrays.clear();
    DestroyTimingQueries();
    DestroyPostResources();
    for (auto& shader : m_PostShaders) {
        shader.reset();
    }
    DestroyShadowResources();
    m_InstanceBuffer.reset();
    m_LightingUbo.reset();
    m_WhiteTexture.reset();
    m_ShadowDebugShader.reset();
    m_ShadowDepthShader.reset();
    m_InstancedShader.reset();
    m_Shader.reset();
}

void GLRenderer3D::CreateTimingQueries() {
    if (m_IsUiShader) {
        return;
    }
    // 注意：glGenQueries 只保留名字，查询对象要到首次 glBeginQuery 才真正创建，
    // 此前 glIsQuery 恒返回 GL_FALSE（GL 3.3 规范 §2.15），不能用它校验。
    while (glGetError() != GL_NO_ERROR) {
    }
    bool ok = true;
    for (u32 slot = 0; slot < kTimingSlots && ok; ++slot) {
        for (u32 pass = 0; pass < kTimedPasses && ok; ++pass) {
            glGenQueries(1, &m_TimeQueries[slot][pass]);
            if (m_TimeQueries[slot][pass] == 0 || glGetError() != GL_NO_ERROR) {
                m_TimeQueries[slot][pass] = 0;
                ok = false;
            }
        }
    }
    m_TimingReady = ok;
    if (!ok) {
        GS_LOG_WARN("Renderer3D(GL): GPU 计时查询创建失败，逐 pass 计时不可用");
        DestroyTimingQueries();
        return;
    }
    GS_LOG_INFO("Renderer3D(GL): 逐 pass GPU 计时已就绪（GL_TIME_ELAPSED 双槽异步读回）");
}

void GLRenderer3D::DestroyTimingQueries() {
    for (u32 slot = 0; slot < kTimingSlots; ++slot) {
        for (u32 pass = 0; pass < kTimedPasses; ++pass) {
            if (m_TimeQueries[slot][pass] != 0) {
                glDeleteQueries(1, &m_TimeQueries[slot][pass]);
                m_TimeQueries[slot][pass] = 0;
            }
            m_TimingUsed[slot][pass] = false;
        }
    }
    m_TimingReady = false;
}

void GLRenderer3D::BeginPassTimer(u32 pass) {
    if (!m_TimingReady || pass >= kTimedPasses) {
        return;
    }
    glBeginQuery(GL_TIME_ELAPSED, m_TimeQueries[m_TimingSlot][pass]);
}

void GLRenderer3D::EndPassTimer(u32 pass) {
    if (!m_TimingReady || pass >= kTimedPasses) {
        return;
    }
    glEndQuery(GL_TIME_ELAPSED);
    m_TimingUsed[m_TimingSlot][pass] = true;
}

void GLRenderer3D::CollectPassTimings(u32 slot) {
    if (!m_TimingReady || slot >= kTimingSlots) {
        return;
    }
    for (u32 pass = 0; pass < kTimedPasses; ++pass) {
        if (!m_TimingUsed[slot][pass]) {
            continue;
        }
        GLuint available = 0;
        glGetQueryObjectuiv(m_TimeQueries[slot][pass], GL_QUERY_RESULT_AVAILABLE, &available);
        if (available == 0) {
            continue; // 尚未完成：保留上一帧数值，同槽下轮再取（本轮写入会覆盖旧查询）
        }
        GLuint64 elapsedNs = 0;
        glGetQueryObjectui64v(m_TimeQueries[slot][pass], GL_QUERY_RESULT, &elapsedNs);
        m_LastPassMs[pass] = static_cast<float>(static_cast<double>(elapsedNs) / 1000000.0);
        m_TimingUsed[slot][pass] = false;
    }
}

MaterialDesc GLRenderer3D::DebugAdjustedMaterial(const MaterialDesc& material) const {
    if (!DebugViewIsOverdraw(m_ActiveDebugView)) {
        return material;
    }
    // Overdraw：逐 draw 覆盖管线状态为「加性混合 + 关深度测试/写 + 关剔除」，
    // 每层片元输出固定亮度（着色器 debug 分支 vec3(0.1)），重叠越多越亮。
    MaterialDesc adjusted = material;
    adjusted.state.blend = BlendMode::Additive;
    adjusted.state.depthTest = false;
    adjusted.state.depthWrite = false;
    adjusted.state.cull = FaceCull::None;
    return adjusted;
}

void GLRenderer3D::CreateShadowResources() {
    TextureDesc cascadeDesc;
    cascadeDesc.format = TextureFormat::Depth32F;
    cascadeDesc.layers = static_cast<int>(kShadowCascadeCount);
    cascadeDesc.compare = true;
    cascadeDesc.filter = TextureFilter::Nearest;
    cascadeDesc.wrap = TextureWrap::ClampToEdge;
    m_CascadeShadowTexture = gl::CreateEmptyTexture(kShadowCascadeResolution,
                                                    kShadowCascadeResolution, cascadeDesc);
    TextureDesc spotDesc = cascadeDesc;
    spotDesc.layers = static_cast<int>(kMaxSpotShadows);
    m_SpotShadowTexture = gl::CreateEmptyTexture(kSpotShadowResolution, kSpotShadowResolution,
                                                 spotDesc);
    if (!m_CascadeShadowTexture || !m_SpotShadowTexture) {
        GS_LOG_WARN("Renderer3D(GL): 阴影纹理创建失败（级联 4x2048² / 聚光 8x512²），阴影关闭");
        m_CascadeShadowTexture.reset();
        m_SpotShadowTexture.reset();
        return;
    }

    glGenFramebuffers(1, &m_ShadowFbo);
    if (m_ShadowFbo != 0) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_ShadowFbo);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    glGenVertexArrays(1, &m_ShadowDebugVao);
    GS_LOG_INFO("Renderer3D(GL): 阴影资源已就绪 | 级联 {} 层 {}² | 聚光 {} 层 {}²",
                kShadowCascadeCount, kShadowCascadeResolution, kMaxSpotShadows,
                kSpotShadowResolution);
}

void GLRenderer3D::DestroyShadowResources() {
    if (m_ShadowFbo != 0) {
        glDeleteFramebuffers(1, &m_ShadowFbo);
        m_ShadowFbo = 0;
    }
    if (m_ShadowDebugVao != 0) {
        glDeleteVertexArrays(1, &m_ShadowDebugVao);
        m_ShadowDebugVao = 0;
    }
    m_CascadeShadowTexture.reset();
    m_SpotShadowTexture.reset();
}

// M15.4：把一份材质状态落到 GL 状态机（与 VK 管线状态同源）。
//   blend：Opaque 关混合 / AlphaBlend SRC_ALPHA·ONE_MINUS_SRC_ALPHA / Additive SRC_ALPHA·ONE；
//   depth：depthTest 开关、depthWrite 掩码；半透明一律用 LEQUAL（同深度按提交序叠加），否则 LESS；
//   cull ：None 两侧可见（既有默认）/ Back / Front。
void GLRenderer3D::ApplyPipelineState(const MaterialDesc& material) {
    const PipelineState& state = material.state;
    if (state.depthTest) {
        glEnable(GL_DEPTH_TEST);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDepthFunc(state.blend != BlendMode::Opaque ? GL_LEQUAL : GL_LESS);
    glDepthMask(state.depthWrite ? GL_TRUE : GL_FALSE);
    switch (state.blend) {
        case BlendMode::Opaque:
            glDisable(GL_BLEND);
            break;
        case BlendMode::AlphaBlend:
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case BlendMode::Additive:
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            break;
    }
    if (state.cull == FaceCull::None) {
        glDisable(GL_CULL_FACE);
    } else {
        glEnable(GL_CULL_FACE);
        glCullFace(state.cull == FaceCull::Back ? GL_BACK : GL_FRONT);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void GLRenderer3D::DrawShadowPass() {
    if (m_ShadowDepthShader == nullptr || m_ShadowFbo == 0 || m_CascadeShadowTexture == nullptr) {
        return;
    }
    // M15.6：Normals / Depth / Overdraw 诊断视图跳过阴影深度预通道。
    if (DebugViewSuppressesShadow(m_ActiveDebugView)) {
        return;
    }
    const ShadowStack& shadows = m_LightStack.shadows;
    const bool sunShadow = m_LightStack.hasSun && shadows.sunShadowEnabled &&
                           shadows.cascadeSplits.w > 0.0f;
    const u32 spotCount =
        (shadows.spotShadowEnabled && m_SpotShadowTexture)
            ? std::min(shadows.spotShadowCount, static_cast<u32>(kMaxSpotShadows))
            : 0u;
    if (!sunShadow && spotCount == 0) {
        return;
    }

    GLint prevFbo = 0;
    GLint prevViewport[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevViewport);

    glBindFramebuffer(GL_FRAMEBUFFER, m_ShadowFbo);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(2.0f, 4.0f);
    m_ShadowDepthShader->Bind();

    const auto renderLayers = [&](ITexture& texture, int resolution, u32 layers,
                                  const auto& matrixAt) {
        const GLuint textureId = static_cast<GLuint>(texture.NativeId());
        glViewport(0, 0, resolution, resolution);
        for (u32 layer = 0; layer < layers; ++layer) {
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, textureId, 0,
                                      static_cast<GLint>(layer));
            glClearDepth(1.0);
            glClear(GL_DEPTH_BUFFER_BIT);
            m_ShadowDepthShader->SetMat4("u_ViewProjection", matrixAt(layer));
            for (const PendingMeshDraw& draw : m_Pending) {
                // M15.4：半透明与 alpha test 遮罩不投影（遮罩剔除需深度通道采样贴图，留待后续）。
                if (!draw.receiveLight || draw.mesh == nullptr ||
                    draw.mesh->VertexArray() == nullptr || IsTranslucent(draw.material) ||
                    draw.material.alphaTest) {
                    continue;
                }
                m_ShadowDepthShader->SetMat4("u_Model", draw.model);
                draw.mesh->VertexArray()->Bind();
                glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(draw.mesh->IndexCount()),
                               GL_UNSIGNED_INT, nullptr);
                draw.mesh->VertexArray()->Unbind();
                ++m_Stats.shadowDrawCalls;
                m_Stats.shadowTriangles += draw.mesh->IndexCount() / 3;
            }
        }
    };
    if (sunShadow) {
        renderLayers(*m_CascadeShadowTexture, kShadowCascadeResolution, kShadowCascadeCount,
                     [&](u32 layer) { return shadows.cascadeVP[layer]; });
    }
    if (spotCount > 0) {
        renderLayers(*m_SpotShadowTexture, kSpotShadowResolution, spotCount,
                     [&](u32 layer) { return shadows.spotVP[layer]; });
    }

    m_ShadowDepthShader->Unbind();
    glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    ApplyScene3DState();
}

void GLRenderer3D::DrawDebugShadowView() {
    if (!m_DebugShadowView || m_ShadowDebugShader == nullptr || m_ShadowDebugVao == 0 ||
        m_CascadeShadowTexture == nullptr || DebugViewSuppressesShadow(m_ActiveDebugView)) {
        return;
    }
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    m_ShadowDebugShader->Bind();
    m_ShadowDebugShader->SetInt("u_ShadowCascade", 0);

    const GLuint textureId = static_cast<GLuint>(m_CascadeShadowTexture->NativeId());
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, textureId);
    // 调试视图用普通采样（不比较）：临时关 compare 模式，画完恢复。
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    glBindVertexArray(m_ShadowDebugVao);
    for (int i = 0; i < static_cast<int>(kShadowCascadeCount); ++i) {
        const float x0 = (i & 1) != 0 ? 0.0f : -1.0f;
        const float y0 = (i & 2) != 0 ? 0.0f : -1.0f;
        m_ShadowDebugShader->SetVec4("u_Quad", glm::vec4{x0, y0, 1.0f, 1.0f});
        m_ShadowDebugShader->SetFloat("u_Layer", static_cast<float>(i));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glBindVertexArray(0);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    glActiveTexture(GL_TEXTURE0);
    m_ShadowDebugShader->Unbind();
    ApplyScene3DState();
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
    m_View = camera.GetView();
    m_CameraPosition = camera.Position();
    // M15.6：本帧调试视图（UI 渲染器恒 Lit）+ 上一轮 GPU 计时异步读回（轮换查询槽）。
    m_ActiveDebugView = m_IsUiShader ? RenderDebugView::Lit : NormalizeRenderDebugView(m_DebugView);
    m_TimingSlot = (m_TimingSlot + 1) % kTimingSlots;
    CollectPassTimings(m_TimingSlot);
    m_Stats = {};
    m_Stats.backend = GraphicsApi::OpenGL;
    m_Stats.debugView = m_ActiveDebugView;
    m_Stats.gpuTimingActive = m_TimingReady;
    m_Stats.gpuShadowMs = m_LastPassMs[0];
    m_Stats.gpuSceneMs = m_LastPassMs[1];
    m_Stats.gpuPostMs = m_LastPassMs[2];
    m_Stats.gpuTotalMs = m_LastPassMs[0] + m_LastPassMs[1] + m_LastPassMs[2];
    if (m_LightingUbo != nullptr) {
        // 相机前向（世界空间）：view 旋转部分第三行的负值，用于级联按视空间深度选择。
        const glm::mat4 view = camera.GetView();
        glm::vec3 forward{-view[0][2], -view[1][2], -view[2][2]};
        const float forwardLength = glm::length(forward);
        if (forwardLength > 1.0e-6f) {
            forward /= forwardLength;
        } else {
            forward = glm::vec3{0.0f, 0.0f, -1.0f};
        }
        // 阴影资源不可用时关闭对应标志（不改调用方持有的栈，副本上处理）。
        LightStack stack = m_LightStack;
        if (m_ShadowDepthShader == nullptr || m_CascadeShadowTexture == nullptr) {
            stack.shadows.sunShadowEnabled = false;
        }
        if (m_ShadowDepthShader == nullptr || m_SpotShadowTexture == nullptr) {
            stack.shadows.spotShadowEnabled = false;
        }
        // M15.6：调试视图档位写进副本（→ UBO misc.w），不改调用方的光照栈。
        stack.debugView = m_ActiveDebugView;
        const LightingUboData data = BuildLightingUbo(stack, camera.Position(), forward);
        m_LightingUbo->SetData(&data, sizeof(data));
        m_LightingUbo->Bind(kLightingUniformBinding);
        m_Stats.uboUploadBytes = sizeof(LightingUboData);
    }
    if (!m_IsUiShader && m_CascadeShadowTexture && m_SpotShadowTexture) {
        // 绑定阴影数组纹理到 unit 1/2（compare 采样器由着色器 uniform 指向）。
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D_ARRAY,
                      static_cast<GLuint>(m_CascadeShadowTexture->NativeId()));
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(m_SpotShadowTexture->NativeId()));
        glActiveTexture(GL_TEXTURE0);
    }
    m_Pending.clear();
    m_NextSequence = 0;
    m_InScene = true;
    m_PostActive = false;

    // M15.5：HDR 后处理链。链关闭 / UI 着色器 / 链资源不完整 → 旧 LDR 直渲染路径（逐位回归）。
    // 链开启：把 3D 场景重定向到内部 RGBA16F 目标（可 MSAA），清屏色沿用调用方 Clear 用的
    // 清屏色（GL 清屏状态仍保留着），EndScene 末尾跑链并把结果 present 回调用方 FBO。
    // M15.6：Normals / Depth / Overdraw 诊断视图跳过后处理链（直接写当前目标）。
    if (!m_IsUiShader && m_PostReady && m_PostDesc.enabled &&
        !DebugViewSuppressesPost(m_ActiveDebugView)) {
        GLint viewport[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_VIEWPORT, viewport);
        const int width = viewport[2];
        const int height = viewport[3];
        const PostChainDesc desc = SanitizePostChain(m_PostDesc);
        if (width > 0 && height > 0 && EnsurePostTargets(width, height, desc.msaaSamples)) {
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_PostSavedFbo);
            for (int i = 0; i < 4; ++i) {
                m_PostSavedViewport[i] = viewport[i];
            }
            glGetFloatv(GL_COLOR_CLEAR_VALUE, m_PostSavedClear);
            glBindFramebuffer(GL_FRAMEBUFFER,
                              m_PostSamples > 1 ? m_HdrMsaa.fbo : m_HdrTarget.fbo);
            glViewport(0, 0, m_PostWidth, m_PostHeight);
            glDepthMask(GL_TRUE);
            glClearColor(m_PostSavedClear[0], m_PostSavedClear[1], m_PostSavedClear[2],
                         m_PostSavedClear[3]);
            glClearDepth(1.0);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            m_PostActive = true;
            m_Stats.postChainActive = true;
            m_Stats.postMsaaSamples = m_PostSamples;
        }
    }

    // 3D 绘制状态：深度测试 LESS；深度写/混合按配置（默认不透明：写深度、关混合）。
    ApplyScene3DState();
}

void GLRenderer3D::DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f}, true, m_Material);
}

void GLRenderer3D::DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint, const MaterialDesc& material) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f}, true, material);
}

void GLRenderer3D::DrawMeshUV(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                              const glm::vec4& tint, const Rect& uvRect) {
    Enqueue(mesh, texture, model, tint, uvRect, true, m_Material);
}

void GLRenderer3D::DrawMeshUnlit(const Mesh& mesh, const glm::mat4& model,
                                 const ITexture* texture, const glm::vec4& tint) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f}, false, m_Material);
}

void GLRenderer3D::DrawMeshUnlit(const Mesh& mesh, const glm::mat4& model,
                                 const ITexture* texture, const glm::vec4& tint,
                                 const MaterialDesc& material) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f}, false, material);
}

void GLRenderer3D::Enqueue(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                           const glm::vec4& tint, const Rect& uv, bool receiveLight,
                           const MaterialDesc& material) {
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
    pending.receiveLight = receiveLight;
    pending.material = material;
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

void GLRenderer3D::ComputeSelections(std::vector<PendingMeshDraw>& draws) const {
    for (PendingMeshDraw& draw : draws) {
        draw.selection = LightSelection{};
        if (!draw.receiveLight || !m_LightStack.stackEnabled) {
            continue;
        }
        const glm::vec3 objectPosition{draw.model[3].x, draw.model[3].y, draw.model[3].z};
        // per-object 选光只看物体位置（相机位置不参与评分）→ 相机微移不换光。
        draw.selection = SelectLocalLights(m_LightStack, objectPosition, LightBudget());
    }
}

void GLRenderer3D::DrawSingle(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                              const glm::vec4& tint, const Rect& uv, bool receiveLight,
                              const LightSelection& selection, const MaterialDesc& material) {
    if (!mesh.IsValid() || mesh.VertexArray() == nullptr || texture == nullptr) {
        return;
    }
    ApplyPipelineState(material);
    m_Shader->Bind();
    if (m_LightingUbo != nullptr && !m_IsUiShader) {
        m_LightingUbo->Bind(kLightingUniformBinding);
    }
    m_Shader->SetMat4("u_ViewProjection", m_ViewProjection);
    m_Shader->SetMat4("u_Model", model);
    m_Shader->SetVec4("u_Tint", tint);
    if (!m_IsUiShader) {
        m_Shader->SetFloat("u_ReceiveLight", receiveLight ? 1.0f : 0.0f);
        // M15.4.2：alpha test 阈值（< 0 关闭）；mesh 着色器里按 base.a < u_AlphaCutoff discard。
        m_Shader->SetFloat("u_AlphaCutoff", ShaderAlphaCutoff(material));
        if (m_LightingUbo != nullptr) {
            ApplyLightSelectionUniforms(*m_Shader, selection);
        }
    }
    if (m_IsUiShader) {
        m_Shader->SetVec4("u_UvRect", glm::vec4{uv.x, uv.y, uv.width, uv.height});
    }
    m_Shader->SetInt("u_Texture", 0);
    texture->Bind(0);
    if (!m_IsUiShader) {
        m_Shader->SetFloat("u_Layered", material.layered ? 1.0f : 0.0f);
        if (material.layered) {
            m_Shader->SetVec4("u_LayerUvScale", material.layerUvScale);
            const ITexture* layers[3] = {nullptr, nullptr, nullptr};
            for (u32 i = 0; i < 3; ++i) {
                const ITexture* layer = material.layerTextures[i];
                if (layer == nullptr || !layer->IsValid()) {
                    layer = m_WhiteTexture.get();
                }
                layers[i] = layer;
                if (layers[i] != nullptr) {
                    layers[i]->Bind(3 + i);
                }
            }
            glActiveTexture(GL_TEXTURE0);
        }
    }

    // 属性布局由 Mesh::Create 的 VAO 记录；索引缓冲绑定也是 VAO 状态的一部分。
    mesh.VertexArray()->Bind();
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.IndexCount()), GL_UNSIGNED_INT,
                   nullptr);
    mesh.VertexArray()->Unbind();

    ++m_Stats.drawCalls;
    ++m_Stats.instancesDrawn;
    m_Stats.triangleCount += mesh.IndexCount() / 3;
    // M15.4：队列观测（逐物体路径：遮罩 / 半透明；不透明批走 DrawInstancedBatch 不计入这两项）。
    switch (ClassifyQueue(material)) {
        case RenderQueue::AlphaTest:
            ++m_Stats.alphaTestDraws;
            break;
        case RenderQueue::Translucent:
            ++m_Stats.translucentDraws;
            break;
        default:
            break;
    }
}

bool GLRenderer3D::DrawInstancedBatch(const Mesh& mesh, const ITexture* texture,
                                      u32 firstInstance, u32 instanceCount,
                                      const LightSelection& selection) {
    IVertexArray* variant = GetInstancedArray(mesh);
    if (variant == nullptr || texture == nullptr) {
        return false;
    }
    // 实例化批只装不透明（无 alpha test / 无混合）绘制，统一用默认不透明管线状态；
    // M15.6 Overdraw 调试视图改写为加性混合 + 关深度测试/写。
    ApplyPipelineState(DebugAdjustedMaterial(MaterialDesc{}));
    m_InstancedShader->Bind();
    if (m_LightingUbo != nullptr && !m_IsUiShader) {
        m_LightingUbo->Bind(kLightingUniformBinding);
        ApplyLightSelectionUniforms(*m_InstancedShader, selection);
    }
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
    ComputeSelections(draws);

    // M15.4 三队列：半透明单独成 pass（pass3，按视深度远→近、只测不写）；
    // 不透明 + alpha test 遮罩同在 pass2（深度写），遮罩走逐物体绘制、不进实例化批。
    std::vector<PendingMeshDraw> opaqueDraws;
    std::vector<PendingMeshDraw> translucentDraws;
    opaqueDraws.reserve(draws.size());
    for (PendingMeshDraw& draw : draws) {
        if (IsTranslucent(draw.material)) {
            translucentDraws.push_back(std::move(draw));
        } else {
            opaqueDraws.push_back(std::move(draw));
        }
    }

    // ---- pass2：不透明 + 遮罩 ----
    // UI 着色器带逐字形子 UV，实例化着色器没有该 uniform，强制走逐物体路径（与 VK 一致）。
    const bool canBatch = m_BatchingEnabled && m_InstancedShader != nullptr &&
                          m_InstanceBuffer != nullptr && !m_IsUiShader;
    if (!canBatch) {
        for (const PendingMeshDraw& draw : opaqueDraws) {
            if (draw.mesh == nullptr || draw.texture == nullptr) {
                continue;
            }
            DrawSingle(*draw.mesh, draw.texture, draw.model, draw.tint, draw.uv,
                       draw.receiveLight, draw.selection, DebugAdjustedMaterial(draw.material));
        }
    } else {
        // 无光照绘制与遮罩绘制不进实例化批（实例属性/实例化着色器不含 receiveLight/阈值），
        // 逐物体直画；其余不透明受光绘制参与合批。
        std::vector<PendingMeshDraw> litDraws;
        litDraws.reserve(opaqueDraws.size());
        for (const PendingMeshDraw& draw : opaqueDraws) {
            if (draw.receiveLight && !draw.material.layered &&
                ClassifyQueue(draw.material) == RenderQueue::Opaque) {
                litDraws.push_back(draw);
                continue;
            }
            if (draw.mesh == nullptr || draw.texture == nullptr) {
                continue;
            }
            DrawSingle(*draw.mesh, draw.texture, draw.model, draw.tint, draw.uv,
                       draw.receiveLight, draw.selection, DebugAdjustedMaterial(draw.material));
        }
        if (!litDraws.empty()) {
            BatchBuildResult built = MeshBatchBuilder::Build(std::move(litDraws));
            m_Stats.lightSplitBatches = built.lightSplitBatches;

            // 扁平化上传布局在公共层算一次（GL / VK 共用），避免两后端各写一份导致漂移；
            // GL 用 firstInstanceByBatch 偏移实例属性指针。
            const InstanceUploadPlan plan = MeshBatchBuilder::BuildUploadPlan(built);

            bool uploaded = false;
            if (!plan.instances.empty()) {
                const std::size_t bytes = plan.instances.size() * sizeof(MeshInstance);
                m_InstanceBuffer->SetData(plan.instances.data(), bytes);
                uploaded = m_InstanceBuffer->Size() == bytes;
                if (!uploaded) {
                    GS_LOG_WARN("Renderer3D: 实例缓冲上传失败（{} 字节），本次退回逐物体绘制",
                                bytes);
                }
            }

            for (std::size_t i = 0; i < built.batches.size(); ++i) {
                const MeshBatch& batch = built.batches[i];
                if (batch.mesh == nullptr || batch.instances.empty()) {
                    continue;
                }
                if (batch.instances.size() >= 2 && uploaded &&
                    DrawInstancedBatch(*batch.mesh, batch.texture, plan.firstInstanceByBatch[i],
                                       static_cast<u32>(batch.instances.size()),
                                       batch.selection)) {
                    continue;
                }
                // 单实例批或实例化路径不可用：走原逐物体管线（画面与合批前完全一致）。
                for (const MeshInstance& instance : batch.instances) {
                    DrawSingle(*batch.mesh, batch.texture, instance.model, instance.tint,
                               Rect{0.0f, 0.0f, 1.0f, 1.0f}, true, batch.selection,
                               DebugAdjustedMaterial(MaterialDesc{}));
                }
            }
        }
    }

    // ---- pass3：半透明（视深度远→近，只测不写，逐物体绘制）----
    if (!translucentDraws.empty()) {
        SortTranslucentByViewDepth(translucentDraws, m_View);
        for (const PendingMeshDraw& draw : translucentDraws) {
            if (draw.mesh == nullptr || draw.texture == nullptr) {
                continue;
            }
            DrawSingle(*draw.mesh, draw.texture, draw.model, draw.tint, draw.uv,
                       draw.receiveLight, draw.selection, DebugAdjustedMaterial(draw.material));
        }
    }

    // 半透明 pass 改过混合/深度写状态，恢复到当前材质（后续段/调用方依赖的 3D 状态）。
    ApplyScene3DState();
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

    // M15.3：先渲染主光级联 + 聚光阴影深度图（复用本帧入队的投影物），再做主场景绘制。
    // M15.6：三段（阴影 / 场景 / 后处理）各夹一对 GL_TIME_ELAPSED 查询（异步读回，双槽轮换）。
    BeginPassTimer(0);
    DrawShadowPass();
    EndPassTimer(0);
    BeginPassTimer(1);
    FlushPending();
    DrawDebugShadowView();
    EndPassTimer(1);

    // M15.5：HDR 链收尾（MSAA resolve → 效果序列 → present 回调用方 FBO 并恢复视口）。
    BeginPassTimer(2);
    if (m_PostActive) {
        FinishPostChain();
        m_PostActive = false;
    }
    EndPassTimer(2);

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
                                              const ShaderSource* instancedShader,
                                              const ShaderSource* shadowDepthShader,
                                              const ShaderSource* shadowDebugShader,
                                              const Renderer3DPostShaders* postShaders) {
    auto renderer = std::make_unique<GLRenderer3D>(meshShader, instancedShader, shadowDepthShader,
                                                   shadowDebugShader, postShaders);
    if (!renderer->IsValid()) {
        return nullptr;
    }
    return renderer;
}

} // namespace gl

} // namespace gs
