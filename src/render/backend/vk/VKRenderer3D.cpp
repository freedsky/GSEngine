#include "render/backend/vk/VKRenderer3D.h"

#include "render/Renderer3D.h"

#include "assets/Image.h"
#include "core/Log.h"
#include "render/Buffer.h"
#include "render/Camera3D.h"
#include "render/InstanceBatch.h"
#include "render/LightData.h"
#include "render/Mesh.h"
#include "render/PipelineCache.h"
#include "render/PostProcess.h"
#include "render/RenderQueue.h"
#include "render/Shader.h"
#include "render/Texture.h"
#include "render/UniformBuffer.h"
#include "render/backend/vk/VKBuffer.h"
#include "render/backend/vk/VKDevice.h"
#include "render/backend/vk/VKShader.h"
#include "render/backend/vk/VKTexture.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "render/LightSelection.h"

namespace gs {
namespace {

using namespace vk;

// ShaderDataType → Vulkan 顶点属性格式（同 VKRenderer2D 的映射）。
VkFormat ToVkFormat(ShaderDataType type, bool normalized) noexcept {
    switch (type) {
        case ShaderDataType::Float: return VK_FORMAT_R32_SFLOAT;
        case ShaderDataType::Float2: return VK_FORMAT_R32G32_SFLOAT;
        case ShaderDataType::Float3: return VK_FORMAT_R32G32B32_SFLOAT;
        case ShaderDataType::Float4: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case ShaderDataType::Int: return VK_FORMAT_R32_SINT;
        case ShaderDataType::Int2: return VK_FORMAT_R32G32_SINT;
        case ShaderDataType::Int3: return VK_FORMAT_R32G32B32_SINT;
        case ShaderDataType::Int4: return VK_FORMAT_R32G32B32A32_SINT;
        case ShaderDataType::UByte4:
            return normalized ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8G8B8A8_UINT;
    }
    return VK_FORMAT_R32G32_SFLOAT;
}

// 与 GL 路径一致的持续性错误只告警一次。
bool g_LoggedNotInScene = false;
bool g_LoggedNoPass = false;
bool g_LoggedNoDepth = false;
bool g_LoggedInvalidMesh = false;
bool g_LoggedInvalidTexture = false;

static_assert(offsetof(MeshInstance, model) == 0, "MeshInstance.model 必须在偏移 0");
static_assert(offsetof(MeshInstance, tint) == 64, "MeshInstance.tint 必须在偏移 64");

// 把选光下标打包进两个 vec4 push constant 字段：sel0 = 下标[0..3]，sel1 = 下标[4..6] + 数量(.w)。
void ApplyLightSelectionUniforms(IShader& shader, const LightSelection& selection) {
    const auto index = [&selection](u32 slot) -> float {
        return slot < selection.count ? static_cast<float>(selection.indices[slot]) : 0.0f;
    };
    shader.SetVec4("u_LightSel0", glm::vec4{index(0), index(1), index(2), index(3)});
    shader.SetVec4("u_LightSel1",
                   glm::vec4{index(4), index(5), index(6), static_cast<float>(selection.count)});
}

// MSAA 档位 → Vulkan 采样计数位（M15.5；非法值按 1x）。
VkSampleCountFlagBits ToSampleFlag(int samples) noexcept {
    switch (NormalizeMsaaSamples(samples)) {
        case 4:
            return VK_SAMPLE_COUNT_4_BIT;
        case 2:
            return VK_SAMPLE_COUNT_2_BIT;
        default:
            return VK_SAMPLE_COUNT_1_BIT;
    }
}

class VKRenderer3D final : public IRenderer3D {
public:
    VKRenderer3D(VKContext& context, VKDevice& device, const ShaderSource& meshShader,
                 const ShaderSource* instancedShader, const ShaderSource* shadowDepthShader,
                 const ShaderSource* shadowDebugShader,
                 const Renderer3DPostShaders* postShaders);
    ~VKRenderer3D() override;

    VKRenderer3D(const VKRenderer3D&) = delete;
    VKRenderer3D& operator=(const VKRenderer3D&) = delete;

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
    // M15.4：当前材质（SetMaterial 设置；4 参 DrawMesh 使用）。管线状态进缓存 key，
    // 切换材质不再清空整个管线缓存（LRU 上限 256 负责收敛）。
    void SetMaterial(const MaterialDesc& material) override { m_Material = material; }
    // UI 3D 兼容开关（接线自 Renderer3DFactory::CreateUIRenderer3D）：改写当前材质的混合/深度写。
    void SetAlphaBlend(bool enabled) override {
        m_Material.state.blend = enabled ? BlendMode::AlphaBlend : BlendMode::Opaque;
    }
    void SetDepthWrite(bool enabled) override { m_Material.state.depthWrite = enabled; }
    void SetLightStack(const LightStack& stack) override { m_LightStack = stack; }
    // VK：K 由设备 push constant 能力探测（4..7）；本机 256B → K=7。
    [[nodiscard]] u32 MaxLightsPerObject() const noexcept override {
        return m_MaxLightsPerObject;
    }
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
    // M15.5：HDR + MSAA + 后处理链配置（只保存，BeginScene 决定本帧是否启用）。
    void SetPostChain(const PostChainDesc& desc) override { m_PostDesc = desc; }
    // M15.6 渲染调试视图档位（Lit / Normals / Depth / ShadowCascades / LightRanges / Overdraw）。
    void SetRenderDebugView(RenderDebugView view) override {
        m_DebugView = NormalizeRenderDebugView(view);
    }
    [[nodiscard]] RenderDebugView DebugView() const noexcept override { return m_DebugView; }

private:
    // 后处理链全屏着色器下标（与 assets/shaders/{gl,vk}/post_*.frag 一一对应）。
    enum PostShaderIndex : int {
        kPostPrefilter = 0,
        kPostDown,
        kPostUp,
        kPostCombine,
        kPostTonemap,
        kPostGrading,
        kPostFxaa,
        kPostPresent,
        kPostShaderCount
    };

    // VK 图形管线缓存条目（M15.4：key 扩为 pass / format / instanced / 完整 PipelineState；
    // M15.5 追加 samples：MSAA 档位进管线缓存 key，不进材质状态）。
    // alpha test 走 uniform（u_AlphaCutoff），不改管线状态，故不进 key。
    struct PipelineEntry {
        VkRenderPass pass = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        bool instanced = false;
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
        PipelineState state{};
        VkPipeline pipeline = VK_NULL_HANDLE;
        u64 lastUse = 0;   // LRU 访问时钟（FindLeastRecentlyUsed 选最小者逐出）
    };

    // 后处理全屏管线缓存条目：key = pass + 颜色格式 + 着色器下标
    // （中间 pass 共用 m_PostRenderPass；present 按调用方 pass/格式各自缓存）。
    struct PostPipelineEntry {
        VkRenderPass pass = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        int shader = -1;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    // 解析当前 pass / 颜色格式 / 命令缓冲并校验深度附件；失败告警一次并返回 false。
    [[nodiscard]] bool EnsureDrawTarget(VkRenderPass& pass, VkFormat& format,
                                        VkCommandBuffer& cmd);
    [[nodiscard]] VkPipeline GetOrCreatePipeline(VkRenderPass pass, VkFormat format,
                                                 const VKVertexArray& vertexArray, bool instanced,
                                                 const PipelineState& state);
    [[nodiscard]] VkPipeline CreatePipeline(VkRenderPass pass, VkFormat format,
                                            const VKVertexArray& vertexArray, bool instanced,
                                            const PipelineState& state);
    void DestroyCachedPipelines();

    // ---- M15.6 渲染调试视图 + 逐 pass GPU 计时（时间戳查询池，每帧槽一个）----
    static constexpr u32 kTimingQueryCount = 6; // 0/1 阴影、2/3 场景、4/5 后处理
    void CreateTimingQueries();
    void DestroyTimingQueries();
    void RecordFrameBegin(VkCommandBuffer cmd);
    void WriteTimestamp(u32 index);
    void CollectTimings();
    void UpdateTimingStats();
    [[nodiscard]] MaterialDesc DebugAdjustedMaterial(const MaterialDesc& material) const;

    // ---- M15.3 阴影 ----
    void CreateShadowResources();
    void DestroyShadowResources();
    void DrawShadowPass();
    void DrawDebugShadowView();
    [[nodiscard]] VkPipeline GetOrCreateShadowPipeline(const VKVertexArray& vertexArray);
    [[nodiscard]] VkPipeline GetOrCreateDebugPipeline(VkRenderPass pass, VkFormat format);

    // ---- M15.5 HDR + MSAA + 后处理链 ----
    void CreatePostResources(const Renderer3DPostShaders& shaders);
    void DestroyPostResources();
    [[nodiscard]] bool EnsurePostTargets(u32 width, u32 height, int samples);
    void ReleasePostTargets();
    [[nodiscard]] bool CreateHdrSinglePass();
    [[nodiscard]] bool CreateHdrMsaaPass(int samples);
    [[nodiscard]] bool CreatePostRenderPass();
    void RunPostChain();
    void RecordPostPass(int shaderIndex, VkFramebuffer framebuffer, u32 width, u32 height,
                        const VKTexture& srcA, const VKTexture* srcB);
    [[nodiscard]] VkPipeline GetOrCreatePostPipeline(VkRenderPass pass, VkFormat format,
                                                     int shaderIndex);
    [[nodiscard]] VkPipeline CreatePostPipeline(VkRenderPass pass, VkFormat format,
                                                int shaderIndex);
    void DestroyPostPipelines();
    [[nodiscard]] VkDescriptorSet AllocatePostSet(const VKTexture& a, const VKTexture* b);

    void FlushPending();
    void Enqueue(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                 const glm::vec4& tint, const Rect& uv, bool receiveLight,
                 const MaterialDesc& material);
    void ComputeSelections(std::vector<PendingMeshDraw>& draws) const;
    [[nodiscard]] VkDescriptorSet GetOrCreateLayerDescriptorSet(const VKTexture& baseTexture,
                                                                const MaterialDesc& material);
    void DrawSingle(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                    const glm::vec4& tint, const Rect& uv, bool receiveLight,
                    const LightSelection& selection, const MaterialDesc& material,
                    VkRenderPass pass, VkFormat format, VkCommandBuffer cmd);
    // 返回 false 表示实例化路径不可用（未配置/变体或管线创建失败），调用方退回逐物体绘制。
    [[nodiscard]] bool DrawInstancedBatch(const Mesh& mesh, const ITexture* texture,
                                          const LightSelection& selection, VkRenderPass pass,
                                          VkFormat format, VkCommandBuffer cmd, u32 firstInstance,
                                          u32 instanceCount);
    // 为某个 Mesh 的 VAO 构建（并缓存）带实例属性的 VAO 变体。返回 nullptr 表示失败。
    [[nodiscard]] VKVertexArray* GetInstancedArray(const Mesh& mesh);

    VKContext* m_Context = nullptr;
    VKDevice* m_Device = nullptr;

    std::unique_ptr<VKShader> m_Shader;            // Mesh/UI 布局（144 / 160 字节 push constant）
    std::unique_ptr<VKShader> m_InstancedShader;   // 可选：MeshInstanced 布局（64 字节）
    std::unique_ptr<VKShader> m_ShadowDepthShader; // 可选：阴影深度预通道（128 字节 push）
    std::unique_ptr<VKShader> m_ShadowDebugShader; // 可选：四象限调试视图
    std::shared_ptr<VKTexture> m_WhiteTexture;     // texture == nullptr 时的 1×1 白纹理
    std::shared_ptr<VKTexture> m_CascadeShadowTex; // 4 层 2048² Depth32F（compare）
    std::shared_ptr<VKTexture> m_SpotShadowTex;    // 8 层 512² Depth32F（compare）
    VkRenderPass m_ShadowRenderPass = VK_NULL_HANDLE;
    std::vector<VkImageView> m_ShadowLayerViews;   // 逐层 2D 视图（framebuffer 用）
    std::shared_ptr<IVertexBuffer> m_InstanceBuffer;   // Dynamic：每帧整块上传实例数据
    std::shared_ptr<IUniformBuffer> m_LightingUbo;     // 每帧光照/环境/雾（set 1）
    VkDescriptorSet m_ShadowSet = VK_NULL_HANDLE;      // set 2：compare 采样器（mesh 用）
    VkDescriptorSet m_DebugShadowSet = VK_NULL_HANDLE; // set 0：普通采样器（调试视图用）
    VkSampler m_DebugSampler = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> m_ShadowFramebuffers;
    std::unordered_map<u64, VkPipeline> m_ShadowPipelines; // key = stride<<32 | positionOffset
    VkRenderPass m_DebugPipelinePass = VK_NULL_HANDLE;
    VkFormat m_DebugPipelineFormat = VK_FORMAT_UNDEFINED;
    VkPipeline m_DebugPipeline = VK_NULL_HANDLE;
    bool m_ShadowResourceReady = false;
    bool m_DebugShadowView = false;

    // ---- M15.5：HDR 场景目标 / 后处理链资源 ----
    std::unique_ptr<VKShader> m_PostShaders[kPostShaderCount];
    bool m_PostReady = false;
    PostChainDesc m_PostDesc{};
    bool m_PostActive = false;     // 本帧 BeginScene 决定启用后处理链
    int m_PostSamples = 1;
    int m_PostWidth = 0;
    int m_PostHeight = 0;
    VkExtent2D m_PostExtent{};
    // HDR 场景目标：RGBA16F（单采样结果 / MSAA resolve 目标）+ 深度 D32；
    // MSAA>1 时另建原始多重采样颜色/深度图像（不经 VKTexture，它固定 1 采样）。
    std::shared_ptr<VKTexture> m_HdrResolve;
    std::shared_ptr<VKTexture> m_HdrDepth;
    VkImage m_MsaaColorImage = VK_NULL_HANDLE;
    VmaAllocation m_MsaaColorAlloc = VK_NULL_HANDLE;
    VkImageView m_MsaaColorView = VK_NULL_HANDLE;
    VkImage m_MsaaDepthImage = VK_NULL_HANDLE;
    VmaAllocation m_MsaaDepthAlloc = VK_NULL_HANDLE;
    VkImageView m_MsaaDepthView = VK_NULL_HANDLE;
    VkRenderPass m_HdrSinglePass = VK_NULL_HANDLE;
    VkRenderPass m_HdrMsaaPass = VK_NULL_HANDLE;
    VkFramebuffer m_HdrSingleFb = VK_NULL_HANDLE;
    VkFramebuffer m_HdrMsaaFb = VK_NULL_HANDLE;
    // 后处理中间目标（全分辨率 ping/pong + Bloom 降采样 4 级 + 升采样 3 级）
    std::shared_ptr<VKTexture> m_PostPing;
    std::shared_ptr<VKTexture> m_PostPong;
    std::shared_ptr<VKTexture> m_BloomDown[kBloomLevels];
    std::shared_ptr<VKTexture> m_BloomUp[kBloomUpLevels];
    VkFramebuffer m_PostPingFb = VK_NULL_HANDLE;
    VkFramebuffer m_PostPongFb = VK_NULL_HANDLE;
    VkFramebuffer m_BloomDownFb[kBloomLevels]{};
    VkFramebuffer m_BloomUpFb[kBloomUpLevels]{};
    VkRenderPass m_PostRenderPass = VK_NULL_HANDLE;
    // 每帧槽一个后处理描述符池（BeginScene 后首次使用时按帧序号重置，避免与在飞帧冲突）
    VkDescriptorPool m_PostPools[kFramesInFlight]{};
    u32 m_PostPoolResetSerial = 0xFFFFFFFFu;
    std::vector<PostPipelineEntry> m_PostPipelines;
    // 当前场景绘制管线应使用的采样数（后处理开启时 = MSAA 档位，否则 1x）。
    VkSampleCountFlagBits m_PipelineSamples = VK_SAMPLE_COUNT_1_BIT;

    // key = Mesh 自带 VAO（每个 Mesh 唯一）；value = 带实例属性/实例缓冲引用的变体 VAO。
    std::unordered_map<const IVertexArray*, std::shared_ptr<VKVertexArray>> m_InstancedArrays;

    // M17.4：4 层组合描述符集缓存（key = layer0..3 的 VKTexture*；视图/布局变化时原地重写）。
    struct LayerDescriptorEntry {
        VkDescriptorSet set = VK_NULL_HANDLE;
        std::array<VkImageView, 4> views{};
        std::array<VkImageLayout, 4> layouts{};
    };
    std::map<std::array<const VKTexture*, 4>, LayerDescriptorEntry> m_LayerDescriptorSets;

    std::vector<PendingMeshDraw> m_Pending;
    u64 m_NextSequence = 0;

    std::vector<PipelineEntry> m_Pipelines;
    // GL 约定（NDC y 向上、z ∈ [-1,1]）→ Vulkan 约定（NDC y 向下、z ∈ [0,1]）的修正矩阵：
    //   y' = -y；z' = 0.5*z + 0.5*w。只左乘到 u_ViewProjection 上（模型矩阵不动），
    //   公共 Camera3D 与着色器顶点数据保持纯 GL 约定，和 VKRenderer2D 的 flipY 同一个思路。
    glm::mat4 m_ClipCorrection{1.0f};
    glm::mat4 m_ViewProjection{1.0f};
    glm::mat4 m_View{1.0f};   // M15.4：半透明队列按视空间深度排序用
    glm::vec3 m_CameraPosition{0.0f};
    LightStack m_LightStack = MakeLegacyLightStack();
    // M15.4：当前材质（SetMaterial 设置；4 参 DrawMesh 使用）。
    MaterialDesc m_Material;

    Renderer3DStats m_Stats;
    u32 m_PipelineGeneration = 0;
    u64 m_PipelineUseClock = 0;
    u32 m_MaxLightsPerObject = 4;
    u32 m_LightBudgetOverride = 0;
    bool m_Valid = false;
    bool m_InScene = false;
    bool m_BatchingEnabled = true;
    bool m_IsUiShader = false; // ui 着色器才有 u_UvRect；mesh 着色器不写该 uniform

    // ---- M15.6 渲染调试视图 + GPU 计时状态 ----
    RenderDebugView m_DebugView = RenderDebugView::Lit;
    RenderDebugView m_ActiveDebugView = RenderDebugView::Lit;
    VkQueryPool m_TimePools[kFramesInFlight]{};
    bool m_TimingReady = false;
    bool m_TimingIssued[kFramesInFlight]{};  // 本帧命令缓冲已录制时间戳（尚未提交）
    bool m_TimingPending[kFramesInFlight]{}; // 已提交、可带可用性位查询
    float m_LastPassMs[3] = {0.0f, 0.0f, 0.0f};
    float m_TimestampPeriodNs = 0.0f;
    bool m_FrameHookRegistered = false;
};

VKRenderer3D::VKRenderer3D(VKContext& context, VKDevice& device, const ShaderSource& meshShader,
                           const ShaderSource* instancedShader,
                           const ShaderSource* shadowDepthShader,
                           const ShaderSource* shadowDebugShader,
                           const Renderer3DPostShaders* postShaders)
    : m_Context(&context), m_Device(&device) {
    m_ClipCorrection[1][1] = -1.0f;
    m_ClipCorrection[2][2] = 0.5f;
    m_ClipCorrection[3][2] = 0.5f;

    const u32 maxPush = context.DeviceProperties().limits.maxPushConstantsSize;
    // 每物体光源上限 K：在 128B 规范保底之外，每多 16B push 预算允许 +1 盏，夹在 4..7。
    // 本机 maxPushConstantsSize=256 → (256-128)/16=8 → K=7。
    m_MaxLightsPerObject = std::clamp(maxPush > 128u ? (maxPush - 128u) / 16u : 0u, 4u,
                                      kMaxSelectedLights);
    if (maxPush < kMeshPushConstantBytes) {
        GS_LOG_ERROR("Renderer3D: 设备 maxPushConstantsSize={} 小于 3D 布局所需的 {} 字节",
                     maxPush, kMeshPushConstantBytes);
        return;
    }

    m_IsUiShader = (meshShader.name == "ui");
    if (m_IsUiShader &&
        context.DeviceProperties().limits.maxPushConstantsSize < kUiPushConstantBytes) {
        GS_LOG_ERROR("Renderer3D: 设备 maxPushConstantsSize={} 小于 UI 布局所需的 {} 字节",
                     context.DeviceProperties().limits.maxPushConstantsSize,
                     kUiPushConstantBytes);
        return;
    }

    // Mesh 布局：set 0 纹理 + push constant { u_ViewProjection, u_Model, u_Tint }；
    // UI 布局：再追加 u_UvRect（逐字形子 UV）。
    m_Shader = std::make_unique<VKShader>(context, meshShader,
                                          m_IsUiShader ? VKShaderKind::UI : VKShaderKind::Mesh);
    if (!m_Shader->IsValid()) {
        GS_LOG_ERROR("Renderer3D: {}着色器创建失败（Vulkan 需要有效 SPIR-V）",
                     m_IsUiShader ? "UI " : "网格");
        m_Shader.reset();
        return;
    }

    // 1×1 白纹理：与 GL 路径相同的 Nearest / ClampToEdge 约定。
    Image white;
    white.width = 1;
    white.height = 1;
    white.channels = 4;
    white.pixels.assign(4, 255);
    TextureDesc whiteDesc;
    whiteDesc.filter = TextureFilter::Nearest;
    whiteDesc.wrap = TextureWrap::ClampToEdge;
    m_WhiteTexture = std::make_shared<VKTexture>(context, white, whiteDesc);
    if (!m_WhiteTexture->IsValid()) {
        GS_LOG_ERROR("Renderer3D: 1x1 白纹理创建失败");
        m_WhiteTexture.reset();
        m_Shader.reset();
        return;
    }

    // 实例化着色器可选：缺省/创建失败只关闭自动合批，逐物体路径不受影响。
    if (instancedShader != nullptr) {
        m_InstancedShader =
            std::make_unique<VKShader>(context, *instancedShader, VKShaderKind::MeshInstanced);
        if (!m_InstancedShader->IsValid()) {
            GS_LOG_WARN(
                "Renderer3D: 实例化着色器创建失败（Vulkan 需要有效 SPIR-V），自动合批关闭（退回逐"
                "物体绘制）");
            m_InstancedShader.reset();
        } else {
            m_InstanceBuffer = CreateVertexBuffer(context, BufferUsage::Dynamic);
            if (!m_InstanceBuffer) {
                GS_LOG_WARN("Renderer3D: 实例缓冲创建失败，自动合批关闭（退回逐物体绘制）");
                m_InstancedShader.reset();
            }
        }
    }
    m_BatchingEnabled = m_InstancedShader != nullptr;

    // 光照 UBO（M15.1）：set 1 / binding 0，非 UI 着色器的管线布局已包含该 set。
    if (!m_IsUiShader) {
        m_LightingUbo = CreateUniformBuffer(static_cast<u32>(sizeof(LightingUboData)),
                                             BufferUsage::Dynamic);
        if (!m_LightingUbo) {
            GS_LOG_WARN("Renderer3D(VK): 光照 UBO 创建失败，光照栈路径不可用（回退兼容默认光）");
        }
    }

    // M15.3：阴影着色器与深度目标（仅场景网格渲染器；UI 或无 shadowdepth.spv 时关闭阴影）。
    if (!m_IsUiShader && shadowDepthShader != nullptr) {
        m_ShadowDepthShader = std::make_unique<VKShader>(context, *shadowDepthShader,
                                                         VKShaderKind::ShadowDepth);
        if (!m_ShadowDepthShader->IsValid()) {
            GS_LOG_WARN("Renderer3D(VK): 阴影深度着色器创建失败，阴影关闭");
            m_ShadowDepthShader.reset();
        }
        if (shadowDebugShader != nullptr) {
            m_ShadowDebugShader =
                std::make_unique<VKShader>(context, *shadowDebugShader, VKShaderKind::ShadowDebug);
            if (!m_ShadowDebugShader->IsValid()) {
                GS_LOG_WARN("Renderer3D(VK): 阴影调试着色器创建失败，阴影调试视图关闭");
                m_ShadowDebugShader.reset();
            }
        }
        if (m_ShadowDepthShader != nullptr) {
            CreateShadowResources();
        }
    }
    // Mesh/MeshInstanced 管线布局固定含 set 2；阴影不可用时也要有合法描述符集（指向白纹理）。
    if (!m_IsUiShader && m_ShadowSet == VK_NULL_HANDLE && m_WhiteTexture != nullptr) {
        m_ShadowSet = context.AllocateShadowDescriptorSet();
        if (m_ShadowSet != VK_NULL_HANDLE) {
            VkDescriptorImageInfo fallback{m_WhiteTexture->Sampler(), m_WhiteTexture->ImageView(),
                                           m_WhiteTexture->SampleLayout()};
            VkWriteDescriptorSet writes[2]{};
            for (int i = 0; i < 2; ++i) {
                writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[i].dstSet = m_ShadowSet;
                writes[i].dstBinding = static_cast<u32>(i);
                writes[i].descriptorCount = 1;
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[i].pImageInfo = &fallback;
            }
            vkUpdateDescriptorSets(context.Device(), 2, writes, 0, nullptr);
        }
    }

    m_PipelineGeneration = context.SwapchainGeneration();
    // M15.5：HDR + MSAA + 后处理链着色器（仅场景网格渲染器；UI 或无着色器时关闭）。
    if (!m_IsUiShader && postShaders != nullptr) {
        CreatePostResources(*postShaders);
    }
    // M15.6：逐 pass GPU 计时（时间戳查询池 + 帧起步回调里重置，必须在 render pass 之外录制）。
    if (!m_IsUiShader) {
        CreateTimingQueries();
    }
    m_Valid = true;
    GS_LOG_INFO(
        "Renderer3D 已就绪 | {} | 每物体光源 K={}（设备 push 上限 {}B） | Vulkan 管线按目标 "
        "pass/格式/状态缓存 | 自动合批 {}",
        m_IsUiShader ? "UI 着色器（alpha 混合 / 深度写关 / LEQUAL）"
                     : "深度测试 + 多光源 Lambert（太阳 + 本地光选光）",
        m_MaxLightsPerObject, maxPush,
        m_InstancedShader ? "开（实例化管线）" : "关（逐物体绘制）");
}

VKRenderer3D::~VKRenderer3D() {
    // 先延迟销毁管线：管线引用着色器的管道布局，必须在 VKShader 析构把布局交给延迟队列之前入队，
    // 保证同一个延迟队列里按 FIFO 先销毁管线、再销毁布局与着色器模块。
    DestroyCachedPipelines();

    // 变体 VAO 持有实例缓冲的 shared_ptr，先清变体再释放实例缓冲。
    m_InstancedArrays.clear();
    if (m_FrameHookRegistered && m_Device != nullptr) {
        m_Device->SetFrameBeginRecorder(nullptr);
        m_FrameHookRegistered = false;
    }
    DestroyTimingQueries();
    DestroyPostResources();
    DestroyShadowResources();
    m_InstanceBuffer.reset();
    m_LightingUbo.reset();
    m_WhiteTexture.reset();
    m_ShadowDebugShader.reset();
    m_ShadowDepthShader.reset();
    m_InstancedShader.reset();
    m_Shader.reset();
    m_Device = nullptr;
    m_Context = nullptr;
}

void VKRenderer3D::SetBatching(bool enabled) {
    m_BatchingEnabled = enabled;
}

void VKRenderer3D::BeginScene(const Camera3D& camera) {
    if (!m_Valid) {
        return;
    }
    m_ViewProjection = camera.GetViewProjection();
    m_View = camera.GetView();
    m_CameraPosition = camera.Position();
    // M15.6：本帧调试视图（UI 渲染器恒 Lit）+ 回读已完成槽的 GPU 时间戳（1–2 帧延迟）。
    m_ActiveDebugView = m_IsUiShader ? RenderDebugView::Lit : NormalizeRenderDebugView(m_DebugView);
    CollectTimings();
    m_Stats = {};
    m_Stats.backend = GraphicsApi::Vulkan;
    m_Stats.debugView = m_ActiveDebugView;
    m_Stats.pipelineCacheEntries = m_Pipelines.size();
    UpdateTimingStats();
    if (m_LightingUbo != nullptr) {
        const glm::mat4 view = camera.GetView();
        glm::vec3 forward{-view[0][2], -view[1][2], -view[2][2]};
        const float forwardLength = glm::length(forward);
        if (forwardLength > 1.0e-6f) {
            forward /= forwardLength;
        } else {
            forward = glm::vec3{0.0f, 0.0f, -1.0f};
        }
        LightStack stack = m_LightStack;
        if (!m_ShadowResourceReady) {
            stack.shadows.sunShadowEnabled = false;
            stack.shadows.spotShadowEnabled = false;
        }
        // VK 剪裁修正（y 翻转 + z[0,1]）左乘到阴影矩阵；着色器按 shadowParams.w 解释 z。
        for (u32 i = 0; i < kShadowCascadeCount; ++i) {
            stack.shadows.cascadeVP[i] = m_ClipCorrection * stack.shadows.cascadeVP[i];
        }
        for (u32 i = 0; i < kMaxSpotShadows; ++i) {
            stack.shadows.spotVP[i] = m_ClipCorrection * stack.shadows.spotVP[i];
        }
        // M15.6：调试视图档位写进副本（→ UBO misc.w），不改调用方的光照栈。
        stack.debugView = m_ActiveDebugView;
        LightingUboData data = BuildLightingUbo(stack, camera.Position(), forward);
        data.shadowParams.w = 1.0f;
        m_LightingUbo->SetData(&data, sizeof(data));
        m_Stats.uboUploadBytes = sizeof(LightingUboData);
    }
    m_Pending.clear();
    m_NextSequence = 0;
    m_PipelineSamples = VK_SAMPLE_COUNT_1_BIT;
    m_InScene = true;

    // M15.5：后处理链总开关关闭时不建目标、不动管线（旧路径逐位回归）。
    m_PostActive = false;
    // M15.6：Normals / Depth / Overdraw 诊断视图跳过后处理链（直接写当前目标）。
    if (!m_IsUiShader && m_PostReady && m_PostDesc.enabled &&
        !DebugViewSuppressesPost(m_ActiveDebugView) && m_Device != nullptr &&
        m_Device->InFrame()) {
        const PostChainDesc sanitized = SanitizePostChain(m_PostDesc);
        const int samples = sanitized.msaaSamples;
        VkExtent2D extent = m_Device->CurrentPassExtent();
        if (extent.width == 0 || extent.height == 0) {
            // 调用方还没开 pass（直渲路径首帧）：按设备清屏色惰性开默认 pass 取得尺寸。
            VkFormat ignored = VK_FORMAT_UNDEFINED;
            if (m_Device->EnsureDrawPass(&ignored) != VK_NULL_HANDLE) {
                extent = m_Device->CurrentPassExtent();
            }
        }
        if (extent.width > 0 && extent.height > 0 &&
            EnsurePostTargets(extent.width, extent.height, samples)) {
            m_PostExtent = extent;
            m_PostActive = true;
            m_Stats.postChainActive = true;
            m_Stats.postMsaaSamples = m_PostSamples;
            m_PipelineSamples = ToSampleFlag(m_PostSamples);
        }
    }
}

void VKRenderer3D::DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f}, true, m_Material);
}

void VKRenderer3D::DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint, const MaterialDesc& material) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f}, true, material);
}

void VKRenderer3D::DrawMeshUV(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                              const glm::vec4& tint, const Rect& uvRect) {
    Enqueue(mesh, texture, model, tint, uvRect, true, m_Material);
}

void VKRenderer3D::DrawMeshUnlit(const Mesh& mesh, const glm::mat4& model,
                                 const ITexture* texture, const glm::vec4& tint) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f}, false, m_Material);
}

void VKRenderer3D::DrawMeshUnlit(const Mesh& mesh, const glm::mat4& model,
                                 const ITexture* texture, const glm::vec4& tint,
                                 const MaterialDesc& material) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f}, false, material);
}

void VKRenderer3D::Enqueue(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                           const glm::vec4& tint, const Rect& uv, bool receiveLight,
                           const MaterialDesc& material) {
    if (!m_Valid || m_Context == nullptr || m_Device == nullptr) {
        return;
    }
    if (!m_InScene) {
        if (!g_LoggedNotInScene) {
            g_LoggedNotInScene = true;
            GS_LOG_WARN("Renderer3D: DrawMesh 在 BeginScene/EndScene 之外调用，已忽略");
        }
        return;
    }
    // 跳帧（最小化等 BeginFrame 未开始的帧）：没有命令缓冲可录，静默跳过、不推进统计。
    if (!m_Device->InFrame()) {
        return;
    }

    const auto* vertexArray =
        mesh.IsValid() ? dynamic_cast<const VKVertexArray*>(mesh.VertexArray()) : nullptr;
    if (vertexArray == nullptr) {
        if (!g_LoggedInvalidMesh) {
            g_LoggedInvalidMesh = true;
            GS_LOG_WARN("Renderer3D: DrawMesh 收到无效网格（不是由当前 Vulkan 后端创建的 Mesh），已忽略");
        }
        return;
    }

    const VKTexture* resolvedTexture = nullptr;
    if (texture == nullptr) {
        resolvedTexture = m_WhiteTexture.get();
    } else {
        resolvedTexture = dynamic_cast<const VKTexture*>(texture);
    }
    if (resolvedTexture == nullptr || !resolvedTexture->IsValid()) {
        if (!g_LoggedInvalidTexture) {
            g_LoggedInvalidTexture = true;
            GS_LOG_WARN("Renderer3D: DrawMesh 收到无效纹理（需要 CreateTexture 创建的 Vulkan 纹理），已忽略");
        }
        return;
    }

    // 只入队：真正的绘制在 EndScene 统一分组/合批后提交（M11）。
    // pass/深度/pipeline 的校验在提交时统一进行一次（与延迟提交语义一致）。
    PendingMeshDraw pending;
    pending.mesh = &mesh;
    pending.texture = resolvedTexture;
    pending.model = model;
    pending.tint = tint;
    pending.uv = uv;
    pending.sequence = ++m_NextSequence;
    pending.receiveLight = receiveLight;
    pending.material = material;
    m_Pending.push_back(pending);
}

bool VKRenderer3D::EnsureDrawTarget(VkRenderPass& pass, VkFormat& format, VkCommandBuffer& cmd) {
    format = VK_FORMAT_UNDEFINED;
    // 绑定带深度的离屏 FBO 时 pass 已开着；直接渲染到窗口的默认 pass 没有深度附件，
    // 开启深度测试会产生校验错误，因此在无深度 pass 上拒绝绘制（只告警一次）。
    pass = m_Device->EnsureDrawPass(&format);
    if (pass == VK_NULL_HANDLE) {
        if (!g_LoggedNoPass) {
            g_LoggedNoPass = true;
            GS_LOG_WARN("Renderer3D: 当前没有可用的渲染通道（不在帧内？），绘制被跳过");
        }
        return false;
    }
    if (!m_Device->CurrentPassHasDepth()) {
        if (!g_LoggedNoDepth) {
            g_LoggedNoDepth = true;
            GS_LOG_WARN("Renderer3D: 当前渲染通道没有深度附件（3D 需要 FramebufferDesc::depth=true 的离屏目标），绘制被跳过");
        }
        return false;
    }
    cmd = m_Device->FrameCommandBuffer();
    return cmd != VK_NULL_HANDLE;
}

VKVertexArray* VKRenderer3D::GetInstancedArray(const Mesh& mesh) {
    const auto* base = dynamic_cast<const VKVertexArray*>(mesh.VertexArray());
    if (base == nullptr || m_Context == nullptr) {
        return nullptr;
    }
    if (const auto it = m_InstancedArrays.find(base); it != m_InstancedArrays.end()) {
        return it->second.get();
    }

    std::shared_ptr<VKVertexArray> variant = CreateVertexArray(*m_Context);
    if (!variant) {
        GS_LOG_ERROR("Renderer3D: 实例化顶点数组变体创建失败");
        return nullptr;
    }
    const std::shared_ptr<IVertexBuffer> vertexBuffer = base->VertexBuffer();
    const std::shared_ptr<IIndexBuffer> indexBuffer = base->IndexBuffer();
    if (!vertexBuffer || !indexBuffer) {
        GS_LOG_ERROR("Renderer3D: 网格缺少顶点/索引缓冲，无法创建实例化顶点数组变体");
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

    VKVertexArray* raw = variant.get();
    m_InstancedArrays.emplace(base, std::move(variant));
    return raw;
}

void VKRenderer3D::ComputeSelections(std::vector<PendingMeshDraw>& draws) const {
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

VkDescriptorSet VKRenderer3D::GetOrCreateLayerDescriptorSet(const VKTexture& baseTexture,
                                                            const MaterialDesc& material) {
    if (m_Context == nullptr || !baseTexture.IsValid()) {
        return VK_NULL_HANDLE;
    }
    std::array<const VKTexture*, 4> textures{};
    textures[0] = &baseTexture;
    for (u32 i = 1; i < 4; ++i) {
        const VKTexture* layer = nullptr;
        if (material.layerTextures[i - 1] != nullptr) {
            layer = dynamic_cast<const VKTexture*>(material.layerTextures[i - 1]);
        }
        if (layer == nullptr || !layer->IsValid()) {
            layer = m_WhiteTexture.get();
        }
        if (layer == nullptr) {
            return VK_NULL_HANDLE;
        }
        textures[i] = layer;
    }

    const auto key = textures;
    auto it = m_LayerDescriptorSets.find(key);
    if (it == m_LayerDescriptorSets.end()) {
        VkDescriptorSet allocated = m_Context->AllocateTextureDescriptorSet();
        if (allocated == VK_NULL_HANDLE) {
            return VK_NULL_HANDLE;
        }
        LayerDescriptorEntry entry;
        entry.set = allocated;
        it = m_LayerDescriptorSets.emplace(key, entry).first;
    }
    LayerDescriptorEntry& entry = it->second;
    VkDescriptorImageInfo infos[4]{};
    VkWriteDescriptorSet writes[4]{};
    bool needsWrite = false;
    for (u32 i = 0; i < 4; ++i) {
        const VkImageView view = textures[i]->ImageView();
        const VkImageLayout layout = textures[i]->SampleLayout();
        if (entry.views[i] != view || entry.layouts[i] != layout) {
            entry.views[i] = view;
            entry.layouts[i] = layout;
            needsWrite = true;
        }
        infos[i].sampler = textures[i]->Sampler();
        infos[i].imageView = view;
        infos[i].imageLayout = layout;
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = entry.set;
        writes[i].dstBinding = i;
        writes[i].dstArrayElement = 0;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &infos[i];
    }
    if (needsWrite) {
        vkUpdateDescriptorSets(m_Context->Device(), 4, writes, 0, nullptr);
    }
    return entry.set;
}

void VKRenderer3D::DrawSingle(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                              const glm::vec4& tint, const Rect& uv, bool receiveLight,
                              const LightSelection& selection, const MaterialDesc& material,
                              VkRenderPass pass, VkFormat format, VkCommandBuffer cmd) {
    if (!mesh.IsValid() || texture == nullptr || cmd == VK_NULL_HANDLE) {
        return;
    }
    const auto* vertexArray = dynamic_cast<const VKVertexArray*>(mesh.VertexArray());
    const auto* vkTexture = dynamic_cast<const VKTexture*>(texture);
    if (vertexArray == nullptr || vkTexture == nullptr || !vkTexture->IsValid()) {
        return;
    }
    const VkPipeline pipeline =
        GetOrCreatePipeline(pass, format, *vertexArray, false, material.state);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    const VkBuffer vertexBuffer = vertexArray->CurrentVertexBuffer();
    const VkBuffer indexBuffer = vertexArray->CurrentIndexBuffer();
    if (vertexBuffer == VK_NULL_HANDLE || indexBuffer == VK_NULL_HANDLE) {
        return;
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    // push constant：修正后的 VP + 原样 Model + Tint + 选光下标（UI 着色器再追加逐字形 u_UvRect）。
    m_Shader->SetMat4("u_ViewProjection", m_ClipCorrection * m_ViewProjection);
    m_Shader->SetMat4("u_Model", model);
    m_Shader->SetVec4("u_Tint", tint);
    if (!m_IsUiShader) {
        m_Shader->SetFloat("u_ReceiveLight", receiveLight ? 1.0f : 0.0f);
        // M15.4.2：alpha test 阈值（< 0 关闭）。
        m_Shader->SetFloat("u_AlphaCutoff", ShaderAlphaCutoff(material));
        m_Shader->SetFloat("u_Layered", material.layered ? 1.0f : 0.0f);
        if (material.layered) {
            m_Shader->SetVec4("u_LayerUvScale", material.layerUvScale);
        }
        ApplyLightSelectionUniforms(*m_Shader, selection);
    }
    if (m_IsUiShader) {
        m_Shader->SetVec4("u_UvRect", glm::vec4{uv.x, uv.y, uv.width, uv.height});
    }
    m_Shader->PushConstants(cmd);

    const VkDeviceSize vertexOffset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &vertexOffset);
    vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);

    // 每物体绑定一次纹理描述符集（set 0：binding 0 基础贴图；M17.4 分层时 1..3 层权重贴图）。
    VkDescriptorSet descriptorSet = vkTexture->DescriptorSet();
    if (material.layered && !m_IsUiShader) {
        if (const VkDescriptorSet layerSet = GetOrCreateLayerDescriptorSet(*vkTexture, material);
            layerSet != VK_NULL_HANDLE) {
            descriptorSet = layerSet;
        }
    }
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Shader->PipelineLayout(), 0, 1,
                            &descriptorSet, 0, nullptr);
    // 光照 UBO：set 1 / binding 0，整帧一份（非 UI 着色器）。
    if (m_LightingUbo != nullptr && !m_IsUiShader) {
        const VkDescriptorSet lightingSet =
            reinterpret_cast<VkDescriptorSet>(static_cast<std::uintptr_t>(
                m_LightingUbo->NativeDescriptorSet()));
        if (lightingSet != VK_NULL_HANDLE) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    m_Shader->PipelineLayout(), 1, 1, &lightingSet, 0, nullptr);
        }
        if (m_ShadowSet != VK_NULL_HANDLE) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    m_Shader->PipelineLayout(), 2, 1, &m_ShadowSet, 0, nullptr);
        }
    }

    const u32 indexCount = static_cast<u32>(mesh.IndexCount());
    vkCmdDrawIndexed(cmd, indexCount, 1, 0, 0, 0);

    ++m_Stats.drawCalls;
    ++m_Stats.instancesDrawn;
    m_Stats.triangleCount += mesh.IndexCount() / 3;
    // M15.4：队列观测（逐物体路径：遮罩 / 半透明）。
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

bool VKRenderer3D::DrawInstancedBatch(const Mesh& mesh, const ITexture* texture,
                                      const LightSelection& selection, VkRenderPass pass,
                                      VkFormat format, VkCommandBuffer cmd, u32 firstInstance,
                                      u32 instanceCount) {
    if (m_InstancedShader == nullptr || texture == nullptr || cmd == VK_NULL_HANDLE ||
        instanceCount == 0) {
        return false;
    }
    const auto* vkTexture = dynamic_cast<const VKTexture*>(texture);
    if (vkTexture == nullptr || !vkTexture->IsValid()) {
        return false;
    }
    VKVertexArray* variant = GetInstancedArray(mesh);
    if (variant == nullptr) {
        return false;
    }
    // 当前帧槽的实例缓冲尚未就绪（上传失败/未分配）时退回逐物体绘制。
    if (variant->CurrentInstanceBuffer() == VK_NULL_HANDLE) {
        return false;
    }
    // 实例化批只装不透明（无 alpha test / 无混合）绘制，统一用默认不透明管线状态；
    // M15.6 Overdraw 调试视图改写为加性混合 + 关深度测试/写（进管线缓存 key）。
    const VkPipeline pipeline =
        GetOrCreatePipeline(pass, format, *variant, true, DebugAdjustedMaterial(MaterialDesc{}).state);
    if (pipeline == VK_NULL_HANDLE) {
        return false;
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    // MeshInstanced 布局：push constant = 修正后的 VP + 选光下标（96 字节，顶点 + 片段阶段）。
    m_InstancedShader->SetMat4("u_ViewProjection", m_ClipCorrection * m_ViewProjection);
    ApplyLightSelectionUniforms(*m_InstancedShader, selection);
    m_InstancedShader->PushConstants(cmd);

    const VkDescriptorSet descriptorSet = vkTexture->DescriptorSet();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            m_InstancedShader->PipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
    if (m_LightingUbo != nullptr && !m_IsUiShader) {
        const VkDescriptorSet lightingSet =
            reinterpret_cast<VkDescriptorSet>(static_cast<std::uintptr_t>(
                m_LightingUbo->NativeDescriptorSet()));
        if (lightingSet != VK_NULL_HANDLE) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    m_InstancedShader->PipelineLayout(), 1, 1, &lightingSet, 0,
                                    nullptr);
        }
        if (m_ShadowSet != VK_NULL_HANDLE) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    m_InstancedShader->PipelineLayout(), 2, 1, &m_ShadowSet, 0,
                                    nullptr);
        }
    }

    // 绑定 binding 0 顶点 / binding 1 实例（每实例步进）与索引，firstInstance 定位本批起点。
    variant->DrawInstanced(instanceCount, firstInstance);

    ++m_Stats.drawCalls;
    ++m_Stats.instancedDraws;
    m_Stats.instancesDrawn += instanceCount;
    m_Stats.triangleCount += mesh.IndexCount() / 3 * instanceCount;
    return true;
}

// ============================================================================
// M15.6 渲染调试视图 + 逐 pass GPU 计时（Vulkan 时间戳查询池）
// ============================================================================

void VKRenderer3D::CreateTimingQueries() {
    if (m_IsUiShader || m_Context == nullptr || m_Device == nullptr ||
        m_Context->Device() == VK_NULL_HANDLE) {
        return;
    }
    const VkPhysicalDeviceProperties& props = m_Context->DeviceProperties();
    if (props.limits.timestampPeriod <= 0.0f) {
        GS_LOG_WARN("Renderer3D(VK): 设备时间戳周期为 0，逐 pass GPU 计时不可用");
        return;
    }
    // 图形队列族必须支持时间戳（timestampValidBits > 0）。
    u32 familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(m_Context->PhysicalDevice(), &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    if (familyCount > 0) {
        vkGetPhysicalDeviceQueueFamilyProperties(m_Context->PhysicalDevice(), &familyCount,
                                                 families.data());
    }
    const u32 graphicsFamily = m_Context->GraphicsFamily();
    if (graphicsFamily >= families.size() || families[graphicsFamily].timestampValidBits == 0) {
        GS_LOG_WARN("Renderer3D(VK): 图形队列族不支持时间戳查询，逐 pass GPU 计时不可用");
        return;
    }
    VkQueryPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = kTimingQueryCount;
    bool ok = true;
    for (u32 slot = 0; slot < kFramesInFlight; ++slot) {
        if (!GS_VK_CHECK(vkCreateQueryPool(m_Context->Device(), &info, nullptr,
                                           &m_TimePools[slot]),
                         "vkCreateQueryPool(时间戳)")) {
            m_TimePools[slot] = VK_NULL_HANDLE;
            ok = false;
            break;
        }
    }
    if (!ok) {
        DestroyTimingQueries();
        GS_LOG_WARN("Renderer3D(VK): 时间戳查询池创建失败，逐 pass GPU 计时不可用");
        return;
    }
    m_TimestampPeriodNs = props.limits.timestampPeriod;
    m_TimingReady = true;
    // 查询池必须在 render pass 之外重置：注册到帧起步回调（BeginFrame 录制命令缓冲后立刻调用）。
    m_Device->SetFrameBeginRecorder([this](VkCommandBuffer cmd) { RecordFrameBegin(cmd); });
    m_FrameHookRegistered = true;
    GS_LOG_INFO("Renderer3D(VK): 逐 pass GPU 计时已就绪（时间戳查询池双槽，period={:.1f}ns）",
                static_cast<double>(m_TimestampPeriodNs));
}

void VKRenderer3D::DestroyTimingQueries() {
    if (m_Context != nullptr && m_Context->Device() != VK_NULL_HANDLE) {
        const VkDevice device = m_Context->Device();
        VkQueryPool pools[kFramesInFlight] = {m_TimePools[0], m_TimePools[1]};
        if (pools[0] != VK_NULL_HANDLE || pools[1] != VK_NULL_HANDLE) {
            m_Context->DeferDestroy([device, pools]() {
                for (VkQueryPool pool : pools) {
                    if (pool != VK_NULL_HANDLE) {
                        vkDestroyQueryPool(device, pool, nullptr);
                    }
                }
            });
        }
    }
    for (u32 slot = 0; slot < kFramesInFlight; ++slot) {
        m_TimePools[slot] = VK_NULL_HANDLE;
        m_TimingIssued[slot] = false;
        m_TimingPending[slot] = false;
    }
    m_TimingReady = false;
}

void VKRenderer3D::RecordFrameBegin(VkCommandBuffer cmd) {
    if (!m_TimingReady || cmd == VK_NULL_HANDLE || m_Context == nullptr) {
        return;
    }
    const u32 slot = m_Context->FrameSlotIndex() % kFramesInFlight;
    if (m_TimePools[slot] == VK_NULL_HANDLE) {
        return;
    }
    // 上一帧（另一槽）录制的时间戳此时已随帧尾提交，可转入待回读态；本槽在下方重置后重新录制。
    // 不能在录制当帧就查询：vkCmdResetQueryPool 尚未执行时查询属于未初始化查询（校验 VUID 09401）。
    for (u32 s = 0; s < kFramesInFlight; ++s) {
        if (m_TimingIssued[s]) {
            m_TimingIssued[s] = false;
            m_TimingPending[s] = true;
        }
    }
    // 此时尚未开启任何 render pass（vkCmdResetQueryPool 的硬限制），重置本槽 6 个时间戳。
    vkCmdResetQueryPool(cmd, m_TimePools[slot], 0, kTimingQueryCount);
    m_TimingIssued[slot] = true;
}

void VKRenderer3D::WriteTimestamp(u32 index) {
    if (!m_TimingReady || m_Context == nullptr || index >= kTimingQueryCount) {
        return;
    }
    const u32 slot = m_Context->FrameSlotIndex() % kFramesInFlight;
    const VkCommandBuffer cmd = m_Context->CommandBuffer();
    if (cmd == VK_NULL_HANDLE || m_TimePools[slot] == VK_NULL_HANDLE) {
        return;
    }
    // BOTTOM_OF_PIPE：时间戳落在前面所有命令（含 render pass）完成之后。
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_TimePools[slot], index);
}

void VKRenderer3D::CollectTimings() {
    if (!m_TimingReady || m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return;
    }
    const VkDevice device = m_Context->Device();
    for (u32 slot = 0; slot < kFramesInFlight; ++slot) {
        if (!m_TimingPending[slot] || m_TimePools[slot] == VK_NULL_HANDLE) {
            continue;
        }
        // 带可用性位：每个查询返回 (值, 可用) 两个 u64；stride = 16 字节。
        u64 data[kTimingQueryCount * 2]{};
        const VkResult result = vkGetQueryPoolResults(
            device, m_TimePools[slot], 0, kTimingQueryCount, sizeof(data), data,
            sizeof(u64) * 2,
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (result != VK_SUCCESS && result != VK_NOT_READY) {
            continue;
        }
        bool allAvailable = true;
        for (u32 i = 0; i < kTimingQueryCount; ++i) {
            if (data[i * 2 + 1] == 0) {
                allAvailable = false;
                break;
            }
        }
        if (!allAvailable) {
            continue; // 该槽的帧还在飞：保留旧值，下帧再取
        }
        const double toMs = static_cast<double>(m_TimestampPeriodNs) / 1000000.0;
        for (u32 pass = 0; pass < 3; ++pass) {
            const u64 begin = data[(pass * 2) * 2];
            const u64 end = data[(pass * 2 + 1) * 2];
            const u64 delta = end > begin ? end - begin : 0;
            m_LastPassMs[pass] = static_cast<float>(static_cast<double>(delta) * toMs);
        }
        m_TimingPending[slot] = false;
    }
}

void VKRenderer3D::UpdateTimingStats() {
    m_Stats.gpuTimingActive = m_TimingReady;
    m_Stats.gpuShadowMs = m_LastPassMs[0];
    m_Stats.gpuSceneMs = m_LastPassMs[1];
    m_Stats.gpuPostMs = m_LastPassMs[2];
    m_Stats.gpuTotalMs = m_LastPassMs[0] + m_LastPassMs[1] + m_LastPassMs[2];
}

MaterialDesc VKRenderer3D::DebugAdjustedMaterial(const MaterialDesc& material) const {
    if (!DebugViewIsOverdraw(m_ActiveDebugView)) {
        return material;
    }
    // Overdraw：加性混合 + 关深度测试/写 + 关剔除（着色器 debug 分支每层输出固定亮度）。
    MaterialDesc adjusted = material;
    adjusted.state.blend = BlendMode::Additive;
    adjusted.state.depthTest = false;
    adjusted.state.depthWrite = false;
    adjusted.state.cull = FaceCull::None;
    return adjusted;
}

void VKRenderer3D::CreateShadowResources() {
    if (m_Context == nullptr || m_Device == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return;
    }
    TextureDesc cascadeDesc;
    cascadeDesc.format = TextureFormat::Depth32F;
    cascadeDesc.layers = static_cast<int>(kShadowCascadeCount);
    cascadeDesc.compare = true;
    cascadeDesc.filter = TextureFilter::Nearest;
    cascadeDesc.wrap = TextureWrap::ClampToEdge;
    const auto cascade = CreateEmptyTexture(*m_Context, kShadowCascadeResolution,
                                            kShadowCascadeResolution, cascadeDesc);
    TextureDesc spotDesc = cascadeDesc;
    spotDesc.layers = static_cast<int>(kMaxSpotShadows);
    const auto spot = CreateEmptyTexture(*m_Context, kSpotShadowResolution,
                                         kSpotShadowResolution, spotDesc);
    m_CascadeShadowTex = std::dynamic_pointer_cast<VKTexture>(cascade);
    m_SpotShadowTex = std::dynamic_pointer_cast<VKTexture>(spot);
    if (m_CascadeShadowTex == nullptr || !m_CascadeShadowTex->IsValid() ||
        m_SpotShadowTex == nullptr || !m_SpotShadowTex->IsValid()) {
        GS_LOG_WARN("Renderer3D(VK): 阴影纹理创建失败（级联 4x2048² / 聚光 8x512²），阴影关闭");
        m_CascadeShadowTex.reset();
        m_SpotShadowTex.reset();
        return;
    }

    const VkDevice device = m_Context->Device();
    VkAttachmentDescription attachment{};
    attachment.format = m_CascadeShadowTex->VulkanFormat();
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = m_CascadeShadowTex->SampleLayout();
    VkAttachmentReference depthRef{};
    depthRef.attachment = 0;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 0;
    subpass.pDepthStencilAttachment = &depthRef;
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.dstStageMask = dependency.srcStageMask;
    dependency.srcAccessMask = 0;
    dependency.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo passInfo{};
    passInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    passInfo.attachmentCount = 1;
    passInfo.pAttachments = &attachment;
    passInfo.subpassCount = 1;
    passInfo.pSubpasses = &subpass;
    passInfo.dependencyCount = 1;
    passInfo.pDependencies = &dependency;
    if (!GS_VK_CHECK(vkCreateRenderPass(device, &passInfo, nullptr, &m_ShadowRenderPass),
                     "vkCreateRenderPass(阴影深度)")) {
        m_ShadowRenderPass = VK_NULL_HANDLE;
        m_CascadeShadowTex.reset();
        m_SpotShadowTex.reset();
        return;
    }

    const u32 totalLayers = kShadowCascadeCount + kMaxSpotShadows;
    m_ShadowLayerViews.reserve(totalLayers);
    m_ShadowFramebuffers.reserve(totalLayers);
    for (u32 i = 0; i < totalLayers; ++i) {
        const bool cascadeLayer = i < kShadowCascadeCount;
        const VKTexture& texture = cascadeLayer ? *m_CascadeShadowTex : *m_SpotShadowTex;
        const u32 layer = cascadeLayer ? i : i - kShadowCascadeCount;
        const u32 resolution = cascadeLayer ? static_cast<u32>(kShadowCascadeResolution)
                                            : static_cast<u32>(kSpotShadowResolution);
        const VkImageView view = texture.CreateLayerView(layer);
        if (view == VK_NULL_HANDLE) {
            GS_LOG_WARN("Renderer3D(VK): 阴影层视图创建失败，阴影关闭");
            return;
        }
        m_ShadowLayerViews.push_back(view);
        VkFramebufferCreateInfo fbInfo{};
        fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbInfo.renderPass = m_ShadowRenderPass;
        fbInfo.attachmentCount = 1;
        fbInfo.pAttachments = &view;
        fbInfo.width = resolution;
        fbInfo.height = resolution;
        fbInfo.layers = 1;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        if (!GS_VK_CHECK(vkCreateFramebuffer(device, &fbInfo, nullptr, &framebuffer),
                         "vkCreateFramebuffer(阴影层)")) {
            return;
        }
        m_ShadowFramebuffers.push_back(framebuffer);
    }

    // set 2：compare 采样器（网格着色器用）。
    m_ShadowSet = m_Context->AllocateShadowDescriptorSet();
    if (m_ShadowSet != VK_NULL_HANDLE) {
        VkDescriptorImageInfo cascadeInfo{m_CascadeShadowTex->Sampler(),
                                          m_CascadeShadowTex->ImageView(),
                                          m_CascadeShadowTex->SampleLayout()};
        VkDescriptorImageInfo spotInfo{m_SpotShadowTex->Sampler(), m_SpotShadowTex->ImageView(),
                                       m_SpotShadowTex->SampleLayout()};
        VkWriteDescriptorSet writes[2]{};
        for (int i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = m_ShadowSet;
            writes[i].dstBinding = static_cast<u32>(i);
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = i == 0 ? &cascadeInfo : &spotInfo;
        }
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    }

    // 调试视图：普通（非 compare）采样器 + set 0 描述符集。
    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = VK_FILTER_NEAREST;
    samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.anisotropyEnable = VK_FALSE;
    samplerInfo.maxAnisotropy = 1.0f;
    samplerInfo.compareEnable = VK_FALSE;
    samplerInfo.compareOp = VK_COMPARE_OP_ALWAYS;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = 0.0f;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    samplerInfo.unnormalizedCoordinates = VK_FALSE;
    if (GS_VK_CHECK(vkCreateSampler(device, &samplerInfo, nullptr, &m_DebugSampler),
                    "vkCreateSampler(阴影调试)")) {
        m_DebugShadowSet = m_Context->AllocateTextureDescriptorSet();
        if (m_DebugShadowSet != VK_NULL_HANDLE) {
            // 纹理集布局有 4 个绑定（M17.4）：调试视图只用 binding 0，其余写同一视图保持完整。
            VkDescriptorImageInfo infos[4]{};
            VkWriteDescriptorSet writes[4]{};
            for (u32 i = 0; i < 4; ++i) {
                infos[i] = VkDescriptorImageInfo{m_DebugSampler, m_CascadeShadowTex->ImageView(),
                                                 m_CascadeShadowTex->SampleLayout()};
                writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[i].dstSet = m_DebugShadowSet;
                writes[i].dstBinding = i;
                writes[i].descriptorCount = 1;
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[i].pImageInfo = &infos[i];
            }
            vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);
        }
    }

    m_ShadowResourceReady = m_ShadowRenderPass != VK_NULL_HANDLE &&
                            m_ShadowFramebuffers.size() == totalLayers &&
                            m_ShadowSet != VK_NULL_HANDLE;
    if (m_ShadowResourceReady) {
        GS_LOG_INFO("Renderer3D(VK): 阴影资源已就绪 | 级联 {} 层 {}² | 聚光 {} 层 {}²",
                    kShadowCascadeCount, kShadowCascadeResolution, kMaxSpotShadows,
                    kSpotShadowResolution);
    } else {
        GS_LOG_WARN("Renderer3D(VK): 阴影资源不完整，阴影关闭");
    }
}

void VKRenderer3D::DestroyShadowResources() {
    std::vector<VkPipeline> pipelines;
    pipelines.reserve(m_ShadowPipelines.size() + 1);
    for (const auto& entry : m_ShadowPipelines) {
        if (entry.second != VK_NULL_HANDLE) {
            pipelines.push_back(entry.second);
        }
    }
    m_ShadowPipelines.clear();
    if (m_DebugPipeline != VK_NULL_HANDLE) {
        pipelines.push_back(m_DebugPipeline);
        m_DebugPipeline = VK_NULL_HANDLE;
    }
    m_DebugPipelinePass = VK_NULL_HANDLE;
    m_DebugPipelineFormat = VK_FORMAT_UNDEFINED;

    std::vector<VkFramebuffer> framebuffers = std::move(m_ShadowFramebuffers);
    m_ShadowFramebuffers.clear();
    std::vector<VkImageView> views = std::move(m_ShadowLayerViews);
    m_ShadowLayerViews.clear();
    const VkRenderPass pass = m_ShadowRenderPass;
    m_ShadowRenderPass = VK_NULL_HANDLE;
    const VkSampler sampler = m_DebugSampler;
    m_DebugSampler = VK_NULL_HANDLE;
    m_ShadowSet = VK_NULL_HANDLE;
    m_DebugShadowSet = VK_NULL_HANDLE;
    m_ShadowResourceReady = false;

    const VkDevice device =
        (m_Context != nullptr && m_Context->Device() != VK_NULL_HANDLE) ? m_Context->Device()
                                                                        : VK_NULL_HANDLE;
    if (device != VK_NULL_HANDLE) {
        m_Context->DeferDestroy([device, pipelines = std::move(pipelines),
                                 framebuffers = std::move(framebuffers), views = std::move(views),
                                 pass, sampler]() {
            for (VkPipeline pipeline : pipelines) {
                vkDestroyPipeline(device, pipeline, nullptr);
            }
            for (VkFramebuffer framebuffer : framebuffers) {
                vkDestroyFramebuffer(device, framebuffer, nullptr);
            }
            for (VkImageView view : views) {
                vkDestroyImageView(device, view, nullptr);
            }
            if (pass != VK_NULL_HANDLE) {
                vkDestroyRenderPass(device, pass, nullptr);
            }
            if (sampler != VK_NULL_HANDLE) {
                vkDestroySampler(device, sampler, nullptr);
            }
        });
    }
    m_CascadeShadowTex.reset();
    m_SpotShadowTex.reset();
}

VkPipeline VKRenderer3D::GetOrCreateShadowPipeline(const VKVertexArray& vertexArray) {
    if (m_ShadowDepthShader == nullptr || m_Context == nullptr ||
        m_ShadowRenderPass == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    const std::vector<VertexAttribute>& attributes = vertexArray.Attributes();
    if (attributes.empty()) {
        return VK_NULL_HANDLE;
    }
    const VertexAttribute* position = &attributes.front();
    for (const VertexAttribute& attribute : attributes) {
        if (attribute.location == 0) {
            position = &attribute;
            break;
        }
    }
    const u32 stride = position->stride;
    const u64 key = (static_cast<u64>(stride) << 32) | static_cast<u64>(position->offset);
    if (const auto it = m_ShadowPipelines.find(key); it != m_ShadowPipelines.end()) {
        return it->second;
    }
    if (m_ShadowDepthShader == nullptr || !m_ShadowDepthShader->IsValid()) {
        return VK_NULL_HANDLE;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = m_ShadowDepthShader->VertexModule();
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = m_ShadowDepthShader->FragmentModule();
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = stride;
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attr{};
    attr.location = 0;
    attr.binding = 0;
    attr.format = ToVkFormat(position->type, position->normalized);
    attr.offset = static_cast<u32>(position->offset);
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = 1;
    vertexInput.pVertexAttributeDescriptions = &attr;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkViewport dummyViewport{};
    dummyViewport.width = 1.0f;
    dummyViewport.height = 1.0f;
    dummyViewport.maxDepth = 1.0f;
    VkRect2D dummyScissor{};
    dummyScissor.extent = {1, 1};
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.pViewports = &dummyViewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = &dummyScissor;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_TRUE;
    rasterizer.depthBiasConstantFactor = 1.25f;
    rasterizer.depthBiasSlopeFactor = 1.75f;
    rasterizer.depthBiasClamp = 0.0f;
    rasterizer.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
    depthStencil.stencilTestEnable = VK_FALSE;

    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.logicOp = VK_LOGIC_OP_COPY;
    colorBlend.attachmentCount = 0;

    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_ShadowDepthShader->PipelineLayout();
    pipelineInfo.renderPass = m_ShadowRenderPass;
    pipelineInfo.subpass = 0;
    pipelineInfo.basePipelineIndex = -1;

    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result = vkCreateGraphicsPipelines(m_Context->Device(), VK_NULL_HANDLE, 1,
                                                      &pipelineInfo, nullptr, &pipeline);
    if (result != VK_SUCCESS) {
        GS_LOG_ERROR("Vulkan: 创建阴影深度管线失败: {} ({})", ResultName(result),
                     static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    m_ShadowPipelines.emplace(key, pipeline);
    return pipeline;
}

VkPipeline VKRenderer3D::GetOrCreateDebugPipeline(VkRenderPass pass, VkFormat format) {
    if (m_ShadowDebugShader == nullptr || !m_ShadowDebugShader->IsValid() ||
        m_DebugShadowSet == VK_NULL_HANDLE || m_Context == nullptr) {
        return VK_NULL_HANDLE;
    }
    if (m_DebugPipeline != VK_NULL_HANDLE && m_DebugPipelinePass == pass &&
        m_DebugPipelineFormat == format) {
        return m_DebugPipeline;
    }
    if (m_DebugPipeline != VK_NULL_HANDLE) {
        const VkDevice device = m_Context->Device();
        const VkPipeline old = m_DebugPipeline;
        m_Context->DeferDestroy(
            [device, old]() { vkDestroyPipeline(device, old, nullptr); });
        m_DebugPipeline = VK_NULL_HANDLE;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = m_ShadowDebugShader->VertexModule();
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = m_ShadowDebugShader->FragmentModule();
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

    VkViewport dummyViewport{};
    dummyViewport.width = 1.0f;
    dummyViewport.height = 1.0f;
    dummyViewport.maxDepth = 1.0f;
    VkRect2D dummyScissor{};
    dummyScissor.extent = {1, 1};
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.pViewports = &dummyViewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = &dummyScissor;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_FALSE;
    depthStencil.depthWriteEnable = VK_FALSE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    depthStencil.stencilTestEnable = VK_FALSE;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = VK_FALSE;
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.logicOp = VK_LOGIC_OP_COPY;
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendAttachment;

    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_ShadowDebugShader->PipelineLayout();
    pipelineInfo.renderPass = pass;
    pipelineInfo.subpass = 0;
    pipelineInfo.basePipelineIndex = -1;

    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result = vkCreateGraphicsPipelines(m_Context->Device(), VK_NULL_HANDLE, 1,
                                                      &pipelineInfo, nullptr, &pipeline);
    if (result != VK_SUCCESS) {
        GS_LOG_ERROR("Vulkan: 创建阴影调试管线失败: {} ({})", ResultName(result),
                     static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    m_DebugPipeline = pipeline;
    m_DebugPipelinePass = pass;
    m_DebugPipelineFormat = format;
    return pipeline;
}

void VKRenderer3D::DrawShadowPass() {
    if (!m_ShadowResourceReady || m_ShadowDepthShader == nullptr || m_Context == nullptr ||
        m_Device == nullptr || !m_Device->InFrame() || m_IsUiShader) {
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
        shadows.spotShadowEnabled
            ? std::min(shadows.spotShadowCount, static_cast<u32>(kMaxSpotShadows))
            : 0u;
    if (!sunShadow && spotCount == 0) {
        return;
    }
    struct Caster {
        const VKVertexArray* vertexArray;
        VkBuffer vertexBuffer;
        VkBuffer indexBuffer;
        u32 indexCount;
        glm::mat4 model;
    };
    std::vector<Caster> casters;
    casters.reserve(m_Pending.size());
    for (const PendingMeshDraw& draw : m_Pending) {
        // M15.4：半透明与 alpha test 遮罩不投影（遮罩剔除需深度通道采样贴图，留待后续）。
        if (!draw.receiveLight || draw.mesh == nullptr || !draw.mesh->IsValid() ||
            IsTranslucent(draw.material) || draw.material.alphaTest) {
            continue;
        }
        const auto* vertexArray = dynamic_cast<const VKVertexArray*>(draw.mesh->VertexArray());
        if (vertexArray == nullptr) {
            continue;
        }
        const VkBuffer vertexBuffer = vertexArray->CurrentVertexBuffer();
        const VkBuffer indexBuffer = vertexArray->CurrentIndexBuffer();
        if (vertexBuffer == VK_NULL_HANDLE || indexBuffer == VK_NULL_HANDLE) {
            continue;
        }
        casters.push_back(Caster{vertexArray, vertexBuffer, indexBuffer,
                                 static_cast<u32>(draw.mesh->IndexCount()), draw.model});
    }
    if (casters.empty()) {
        return;
    }

    m_Device->SuspendActivePass();
    const auto recordLayers = [&](u32 firstFramebuffer, int resolution, u32 layers,
                                  const auto& matrixAt) {
        for (u32 layer = 0; layer < layers; ++layer) {
            VkClearValue clearValues[2]{};
            clearValues[0].depthStencil.depth = 1.0f;
            clearValues[0].depthStencil.stencil = 0;
            clearValues[1] = clearValues[0];
            const VkExtent2D extent{static_cast<u32>(resolution), static_cast<u32>(resolution)};
            if (!m_Device->BeginOffscreenPass(m_ShadowRenderPass, VK_FORMAT_UNDEFINED,
                                              m_ShadowFramebuffers[firstFramebuffer + layer], extent,
                                              clearValues, 2, true)) {
                continue;
            }
            const VkCommandBuffer cmd = m_Device->FrameCommandBuffer();
            if (cmd != VK_NULL_HANDLE) {
                m_ShadowDepthShader->SetMat4("u_ViewProjection",
                                             m_ClipCorrection * matrixAt(layer));
                VkPipeline boundPipeline = VK_NULL_HANDLE;
                for (const Caster& caster : casters) {
                    const VkPipeline pipeline =
                        GetOrCreateShadowPipeline(*caster.vertexArray);
                    if (pipeline == VK_NULL_HANDLE) {
                        continue;
                    }
                    if (pipeline != boundPipeline) {
                        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                        boundPipeline = pipeline;
                    }
                    m_ShadowDepthShader->SetMat4("u_Model", caster.model);
                    m_ShadowDepthShader->PushConstants(cmd);
                    const VkDeviceSize offset = 0;
                    vkCmdBindVertexBuffers(cmd, 0, 1, &caster.vertexBuffer, &offset);
                    vkCmdBindIndexBuffer(cmd, caster.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                    vkCmdDrawIndexed(cmd, caster.indexCount, 1, 0, 0, 0);
                    ++m_Stats.shadowDrawCalls;
                    m_Stats.shadowTriangles += caster.indexCount / 3;
                }
            }
            m_Device->EndOffscreenPass();
        }
    };
    if (sunShadow) {
        recordLayers(0, kShadowCascadeResolution, kShadowCascadeCount,
                     [&](u32 layer) { return shadows.cascadeVP[layer]; });
    }
    if (spotCount > 0) {
        recordLayers(kShadowCascadeCount, kSpotShadowResolution, spotCount,
                     [&](u32 layer) { return shadows.spotVP[layer]; });
    }

    // 深度写入 → 后续主 pass 片段着色器采样：显式内存依赖（布局已由 render pass 转到只读）。
    const VkCommandBuffer cmd = m_Device->FrameCommandBuffer();
    if (cmd != VK_NULL_HANDLE) {
        VkImageMemoryBarrier barriers[2]{};
        u32 count = 0;
        const auto addBarrier = [&](const VKTexture& texture, u32 layers) {
            VkImageMemoryBarrier& barrier = barriers[count++];
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            barrier.oldLayout = texture.SampleLayout();
            barrier.newLayout = texture.SampleLayout();
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = texture.RawImage();
            barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            barrier.subresourceRange.baseMipLevel = 0;
            barrier.subresourceRange.levelCount = 1;
            barrier.subresourceRange.baseArrayLayer = 0;
            barrier.subresourceRange.layerCount = layers;
        };
        if (sunShadow) {
            addBarrier(*m_CascadeShadowTex, kShadowCascadeCount);
        }
        if (spotCount > 0) {
            addBarrier(*m_SpotShadowTex, kMaxSpotShadows);
        }
        if (count > 0) {
            vkCmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, count,
                barriers);
        }
    }
    (void)m_Device->ResumeSuspendedPass();
}

void VKRenderer3D::DrawDebugShadowView() {
    if (!m_DebugShadowView || m_ShadowDebugShader == nullptr || m_DebugShadowSet == VK_NULL_HANDLE ||
        !m_ShadowResourceReady || m_Device == nullptr || m_Context == nullptr ||
        DebugViewSuppressesShadow(m_ActiveDebugView)) {
        return;
    }
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (!EnsureDrawTarget(pass, format, cmd)) {
        return;
    }
    const VkPipeline pipeline = GetOrCreateDebugPipeline(pass, format);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            m_ShadowDebugShader->PipelineLayout(), 0, 1, &m_DebugShadowSet, 0,
                            nullptr);
    for (u32 i = 0; i < kShadowCascadeCount; ++i) {
        const float x0 = (i & 1u) != 0 ? 0.0f : -1.0f;
        const float y0 = (i & 2u) != 0 ? 0.0f : -1.0f;
        m_ShadowDebugShader->SetVec4("u_Quad", glm::vec4{x0, y0, 1.0f, 1.0f});
        m_ShadowDebugShader->SetFloat("u_Layer", static_cast<float>(i));
        m_ShadowDebugShader->PushConstants(cmd);
        vkCmdDraw(cmd, 4, 1, 0, 0);
    }
}

void VKRenderer3D::FlushPending() {
    std::vector<PendingMeshDraw> draws = std::move(m_Pending);
    m_Pending.clear();
    if (draws.empty()) {
        m_Stats.savedDraws = 0;
        return;
    }
    m_Stats.submittedDraws = draws.size();
    ComputeSelections(draws);

    VkRenderPass pass = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (!EnsureDrawTarget(pass, format, cmd)) {
        m_Stats.savedDraws = m_Stats.submittedDraws > m_Stats.drawCalls
                                 ? m_Stats.submittedDraws - m_Stats.drawCalls
                                 : 0;
        return;
    }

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
    const bool canBatch = m_BatchingEnabled && m_InstancedShader != nullptr &&
                          m_InstanceBuffer != nullptr && !m_IsUiShader;
    if (!canBatch) {
        for (const PendingMeshDraw& draw : opaqueDraws) {
            if (draw.mesh == nullptr || draw.texture == nullptr) {
                continue;
            }
            DrawSingle(*draw.mesh, draw.texture, draw.model, draw.tint, draw.uv,
                       draw.receiveLight, draw.selection, DebugAdjustedMaterial(draw.material),
                       pass, format, cmd);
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
                       draw.receiveLight, draw.selection, DebugAdjustedMaterial(draw.material),
                       pass, format, cmd);
        }
        if (!litDraws.empty()) {
            BatchBuildResult built = MeshBatchBuilder::Build(std::move(litDraws));
            m_Stats.lightSplitBatches = built.lightSplitBatches;

            // 扁平化上传布局在公共层算一次（GL / VK 共用），避免两后端各写一份导致漂移；
            // Vulkan 用 firstInstanceByBatch 作 vkCmdDrawIndexed 的 firstInstance。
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
                if (batch.mesh == nullptr || batch.texture == nullptr ||
                    batch.instances.empty()) {
                    continue;
                }
                if (batch.instances.size() >= 2 && uploaded &&
                    DrawInstancedBatch(*batch.mesh, batch.texture, batch.selection, pass, format,
                                       cmd, plan.firstInstanceByBatch[i],
                                       static_cast<u32>(batch.instances.size()))) {
                    continue;
                }
                // 单实例批或实例化路径不可用：走原逐物体管线（画面与合批前完全一致）。
                for (const MeshInstance& instance : batch.instances) {
                    DrawSingle(*batch.mesh, batch.texture, instance.model, instance.tint,
                               Rect{0.0f, 0.0f, 1.0f, 1.0f}, true, batch.selection,
                               DebugAdjustedMaterial(MaterialDesc{}), pass, format, cmd);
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
                       draw.receiveLight, draw.selection, DebugAdjustedMaterial(draw.material),
                       pass, format, cmd);
        }
    }

    m_Stats.savedDraws = m_Stats.submittedDraws > m_Stats.drawCalls
                             ? m_Stats.submittedDraws - m_Stats.drawCalls
                             : 0;
}

void VKRenderer3D::EndScene() {
    if (!m_Valid || !m_InScene) {
        return;
    }
    m_InScene = false;
    // M15.6：三段 GPU 时间戳（查询池已在帧起步回调中重置，须在 render pass 之外录制）。
    WriteTimestamp(0);
    DrawShadowPass();
    WriteTimestamp(1);
    bool runPost = m_PostActive && m_PostReady && m_Device != nullptr && m_Context != nullptr &&
                   m_Device->InFrame();
    if (runPost && m_Device->CurrentPass() == VK_NULL_HANDLE) {
        // 调用方没有开 pass（直渲路径或调用顺序异常）：先惰性开默认 pass 以便暂挂。
        VkFormat ignored = VK_FORMAT_UNDEFINED;
        if (m_Device->EnsureDrawPass(&ignored) == VK_NULL_HANDLE) {
            runPost = false;
        }
    }
    if (!runPost) {
        m_PostActive = false;
        m_PipelineSamples = VK_SAMPLE_COUNT_1_BIT;
        WriteTimestamp(2);
        FlushPending();
        DrawDebugShadowView();
        WriteTimestamp(3);
        WriteTimestamp(4);
        WriteTimestamp(5);
        m_ViewProjection = glm::mat4(1.0f);
        return;
    }

    // 1) 暂挂调用方 pass（调用方 FBO 或交换链默认 pass），场景画进 HDR 目标（RGBA16F + D32；
    //    MSAA>1 时为多重采样 pass 并 resolve 到 m_HdrResolve）。
    m_Device->SuspendActivePass();
    const bool multisampled = m_PostSamples > 1;
    const VkRenderPass scenePass = multisampled ? m_HdrMsaaPass : m_HdrSinglePass;
    const VkFramebuffer sceneFramebuffer = multisampled ? m_HdrMsaaFb : m_HdrSingleFb;
    VkClearValue sceneClears[3]{};
    const Color& clearColor = m_Device->ClearColor();
    sceneClears[0].color = {{clearColor.r, clearColor.g, clearColor.b, clearColor.a}};
    // 单采样 pass：附件 [0]=颜色、[1]=深度；MSAA pass：[0]=多重采样颜色、[1]=resolve 颜色、
    // [2]=多重采样深度。深度清屏值必须落在深度附件对应的槽位（否则深度被清成颜色位模式）。
    if (multisampled) {
        sceneClears[1] = sceneClears[0];
        sceneClears[2].depthStencil.depth = 1.0f;
        sceneClears[2].depthStencil.stencil = 0;
    } else {
        sceneClears[1].depthStencil.depth = 1.0f;
        sceneClears[1].depthStencil.stencil = 0;
    }
    if (scenePass == VK_NULL_HANDLE || sceneFramebuffer == VK_NULL_HANDLE ||
        !m_Device->BeginOffscreenPass(scenePass, VK_FORMAT_R16G16B16A16_SFLOAT, sceneFramebuffer,
                                      m_PostExtent, sceneClears, multisampled ? 3u : 2u, true)) {
        // HDR 目标启动失败：恢复调用方 pass 并退回旧路径（本帧后处理放弃）。
        (void)m_Device->ResumeSuspendedPass();
        m_PostActive = false;
        m_Stats.postChainActive = false;
        m_Stats.postMsaaSamples = 1;
        m_PipelineSamples = VK_SAMPLE_COUNT_1_BIT;
        WriteTimestamp(2);
        FlushPending();
        DrawDebugShadowView();
        WriteTimestamp(3);
        WriteTimestamp(4);
        WriteTimestamp(5);
        m_ViewProjection = glm::mat4(1.0f);
        return;
    }
    WriteTimestamp(2);
    FlushPending();
    DrawDebugShadowView();
    m_Device->EndOffscreenPass();
    WriteTimestamp(3);

    // 2) 执行后处理链（全屏 pass 读写 RGBA16F 中间目标），末尾 present 写回调用方 pass。
    WriteTimestamp(4);
    RunPostChain();
    WriteTimestamp(5);

    m_PostActive = false;
    m_PipelineSamples = VK_SAMPLE_COUNT_1_BIT;
    m_ViewProjection = glm::mat4(1.0f);
}

VkPipeline VKRenderer3D::GetOrCreatePipeline(VkRenderPass pass, VkFormat format,
                                             const VKVertexArray& vertexArray, bool instanced,
                                             const PipelineState& state) {
    // 交换链重建后默认 pass 换新句柄（旧 pass/管线已延迟销毁），代数变化时清空本渲染器缓存。
    const u32 generation = m_Context->SwapchainGeneration();
    if (generation != m_PipelineGeneration) {
        DestroyCachedPipelines();
        m_PipelineGeneration = generation;
        m_Stats.pipelineCacheEntries = 0;
    }

    // key = pass + 颜色格式 + 实例化 + 采样数 + 完整管线状态（blend / depthTest / depthWrite / cull）。
    for (PipelineEntry& entry : m_Pipelines) {
        if (entry.pass == pass && entry.format == format && entry.instanced == instanced &&
            entry.samples == m_PipelineSamples && entry.state == state) {
            entry.lastUse = ++m_PipelineUseClock; // 命中刷新 LRU 时钟
            return entry.pipeline;
        }
    }

    // LRU 上限 256（方案 §8）：超限逐出最久未用条目并记日志 + 统计。
    if (m_Pipelines.size() >= kMaxCachedPipelines) {
        std::vector<u64> lastUse;
        lastUse.reserve(m_Pipelines.size());
        for (const PipelineEntry& entry : m_Pipelines) {
            lastUse.push_back(entry.lastUse);
        }
        const std::size_t victim = FindLeastRecentlyUsed(lastUse);
        if (victim != kNoPipelineEviction && m_Context != nullptr) {
            const VkDevice device = m_Context->Device();
            const VkPipeline pipeline = m_Pipelines[victim].pipeline;
            if (pipeline != VK_NULL_HANDLE && device != VK_NULL_HANDLE) {
                m_Context->DeferDestroy(
                    [device, pipeline]() { vkDestroyPipeline(device, pipeline, nullptr); });
            }
            m_Pipelines.erase(m_Pipelines.begin() + static_cast<std::ptrdiff_t>(victim));
            ++m_Stats.pipelineCacheEvictions;
            GS_LOG_WARN("Renderer3D(VK): 管线缓存达到上限 {}，逐出最久未用条目（累计本帧逐出 {}）",
                        kMaxCachedPipelines, m_Stats.pipelineCacheEvictions);
        }
    }

    const VkPipeline pipeline = CreatePipeline(pass, format, vertexArray, instanced, state);
    if (pipeline == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    PipelineEntry entry;
    entry.pass = pass;
    entry.format = format;
    entry.instanced = instanced;
    entry.samples = m_PipelineSamples;
    entry.state = state;
    entry.pipeline = pipeline;
    entry.lastUse = ++m_PipelineUseClock;
    m_Pipelines.push_back(entry);
    m_Stats.pipelineCacheEntries = m_Pipelines.size();
    return pipeline;
}

VkPipeline VKRenderer3D::CreatePipeline(VkRenderPass pass, VkFormat format,
                                        const VKVertexArray& vertexArray, bool instanced,
                                        const PipelineState& state) {
    if (m_Context == nullptr || m_Device == nullptr || m_Shader == nullptr) {
        return VK_NULL_HANDLE;
    }
    const VKShader* shader = m_Shader.get();
    if (instanced) {
        if (m_InstancedShader == nullptr) {
            return VK_NULL_HANDLE;
        }
        shader = m_InstancedShader.get();
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = shader->VertexModule();
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = shader->FragmentModule();
    stages[1].pName = "main";

    // 顶点输入：
    //   binding 0 = Mesh 顶点属性（VK_VERTEX_INPUT_RATE_VERTEX，location 0..3）；
    //   binding 1 = 实例属性（VK_VERTEX_INPUT_RATE_INSTANCE，location 4..8，仅实例化管线）。
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    const std::vector<VertexAttribute>& vertexAttributes = vertexArray.Attributes();
    if (!vertexAttributes.empty()) {
        VkVertexInputBindingDescription binding{};
        binding.binding = 0;
        binding.stride = vertexAttributes.front().stride;
        binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        bindings.push_back(binding);

        attributes.reserve(vertexAttributes.size());
        for (const VertexAttribute& attribute : vertexAttributes) {
            // UI 着色器只用位置(0) + UV(2)，不消费法线(1)/权重(3)；
            // 实例化着色器不消费权重(3)。不声明这些属性可避免校验层
            // "Vertex attribute at location N not consumed by vertex shader" 告警。
            if ((m_IsUiShader && (attribute.location == 1 || attribute.location == 3)) ||
                (instanced && attribute.location == 3)) {
                continue;
            }
            VkVertexInputAttributeDescription description{};
            description.location = attribute.location;
            description.binding = 0;
            description.format = ToVkFormat(attribute.type, attribute.normalized);
            description.offset = static_cast<u32>(attribute.offset);
            attributes.push_back(description);
        }
    }
    if (instanced) {
        const std::vector<VertexAttribute>& instanceAttributes = vertexArray.InstanceAttributes();
        if (!instanceAttributes.empty()) {
            VkVertexInputBindingDescription binding{};
            binding.binding = 1;
            binding.stride = instanceAttributes.front().stride;
            binding.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
            bindings.push_back(binding);

            for (const VertexAttribute& attribute : instanceAttributes) {
                VkVertexInputAttributeDescription description{};
                description.location = attribute.location;
                description.binding = 1;
                description.format = ToVkFormat(attribute.type, attribute.normalized);
                description.offset = static_cast<u32>(attribute.offset);
                attributes.push_back(description);
            }
        }
    }

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = static_cast<u32>(bindings.size());
    vertexInput.pVertexBindingDescriptions = bindings.empty() ? nullptr : bindings.data();
    vertexInput.vertexAttributeDescriptionCount = static_cast<u32>(attributes.size());
    vertexInput.pVertexAttributeDescriptions = attributes.empty() ? nullptr : attributes.data();

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    inputAssembly.primitiveRestartEnable = VK_FALSE;

    // viewport/scissor 用动态状态（VKDevice 在每次 pass 开始时已设置）；
    // 静态占位仍填 1 个，避免部分驱动对空指针的兼容性问题。
    VkViewport dummyViewport{};
    dummyViewport.width = 1.0f;
    dummyViewport.height = 1.0f;
    dummyViewport.minDepth = 0.0f;
    dummyViewport.maxDepth = 1.0f;
    VkRect2D dummyScissor{};
    dummyScissor.extent = {1, 1};
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.pViewports = &dummyViewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = &dummyScissor;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    // 面剔除来自 PipelineState（默认 None：与 GL 侧一致，也不受投影 y 翻转后的绕序影响）。
    switch (state.cull) {
        case FaceCull::Back:
            rasterizer.cullMode = VK_CULL_MODE_BACK_BIT;
            break;
        case FaceCull::Front:
            rasterizer.cullMode = VK_CULL_MODE_FRONT_BIT;
            break;
        case FaceCull::None:
        default:
            rasterizer.cullMode = VK_CULL_MODE_NONE;
            break;
    }
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_FALSE;
    rasterizer.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    // M15.5：采样数进管线缓存 key，必须与目标 pass 的附件采样数一致（普通路径为 1x）。
    multisample.rasterizationSamples = m_PipelineSamples;
    multisample.sampleShadingEnable = VK_FALSE;

    // 3D 核心（M15.4：全部来自 PipelineState，与 GL ApplyPipelineState 一一对应）：
    //   depthTest / depthWrite 开关；半透明（blend != Opaque）比较用 LEQUAL，否则 LESS；
    //   Vulkan NDC z ∈ [0,1]，越小越近。
    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = state.depthTest ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = state.depthWrite ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp =
        state.blend != BlendMode::Opaque ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_LESS;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;

    // 颜色混合：Opaque 关闭 / AlphaBlend SRC_ALPHA·ONE_MINUS_SRC_ALPHA / Additive SRC_ALPHA·ONE。
    VkPipelineColorBlendAttachmentState blendAttachment{};
    if (state.blend == BlendMode::Opaque) {
        blendAttachment.blendEnable = VK_FALSE;
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    } else {
        blendAttachment.blendEnable = VK_TRUE;
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstColorBlendFactor = state.blend == BlendMode::Additive
                                                   ? VK_BLEND_FACTOR_ONE
                                                   : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstAlphaBlendFactor = state.blend == BlendMode::Additive
                                                   ? VK_BLEND_FACTOR_ONE
                                                   : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.logicOpEnable = VK_FALSE;
    colorBlend.logicOp = VK_LOGIC_OP_COPY;
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendAttachment;

    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = shader->PipelineLayout();
    pipelineInfo.renderPass = pass;
    pipelineInfo.subpass = 0;
    pipelineInfo.basePipelineHandle = VK_NULL_HANDLE;
    pipelineInfo.basePipelineIndex = -1;

    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result = vkCreateGraphicsPipelines(m_Context->Device(), VK_NULL_HANDLE, 1,
                                                      &pipelineInfo, nullptr, &pipeline);
    if (result != VK_SUCCESS) {
        GS_LOG_ERROR("Vulkan: 创建 3D {}图形管线失败（格式 {}）: {} ({})",
                     instanced ? "实例化" : "", FormatName(format), ResultName(result),
                     static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

void VKRenderer3D::DestroyCachedPipelines() {
    if (m_Context == nullptr || m_Pipelines.empty()) {
        m_Pipelines.clear();
        return;
    }
    const VkDevice device = m_Context->Device();
    if (device != VK_NULL_HANDLE) {
        for (const PipelineEntry& entry : m_Pipelines) {
            if (entry.pipeline == VK_NULL_HANDLE) {
                continue;
            }
            const VkPipeline pipeline = entry.pipeline;
            m_Context->DeferDestroy(
                [device, pipeline]() { vkDestroyPipeline(device, pipeline, nullptr); });
        }
    }
    m_Pipelines.clear();
    m_Stats.pipelineCacheEntries = 0;
}

// ===================== M15.5：HDR + MSAA + 后处理链 =====================

void VKRenderer3D::CreatePostResources(const Renderer3DPostShaders& shaders) {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE ||
        m_Context->PostSetLayout() == VK_NULL_HANDLE) {
        GS_LOG_WARN("Renderer3D(VK): 后处理描述符布局未就绪，后处理链关闭");
        return;
    }
    const ShaderSource* sources[kPostShaderCount] = {
        shaders.prefilter, shaders.down,  shaders.up,      shaders.combine,
        shaders.tonemap,   shaders.grading, shaders.fxaa,  shaders.present};
    for (int i = 0; i < kPostShaderCount; ++i) {
        if (sources[i] == nullptr) {
            GS_LOG_WARN("Renderer3D(VK): 后处理全屏着色器不完整（缺第 {} 个），后处理链关闭", i);
            for (int j = 0; j < i; ++j) {
                m_PostShaders[j].reset();
            }
            return;
        }
        m_PostShaders[i] =
            std::make_unique<VKShader>(*m_Context, *sources[i], VKShaderKind::Post);
        if (!m_PostShaders[i]->IsValid()) {
            GS_LOG_WARN("Renderer3D(VK): 后处理着色器 '{}' 创建失败，后处理链关闭",
                        sources[i]->name);
            for (int j = 0; j <= i; ++j) {
                m_PostShaders[j].reset();
            }
            return;
        }
    }
    // 每帧槽一个描述符池：后处理链每帧最多 ~16 个全屏 pass，容量留余量。
    constexpr u32 kPostSetsPerFrame = 32;
    const VkDevice device = m_Context->Device();
    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = kPostSetsPerFrame * 2;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = kPostSetsPerFrame;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    for (u32 slot = 0; slot < kFramesInFlight; ++slot) {
        if (!GS_VK_CHECK(vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_PostPools[slot]),
                         "vkCreateDescriptorPool(后处理)")) {
            m_PostPools[slot] = VK_NULL_HANDLE;
            for (int i = 0; i < kPostShaderCount; ++i) {
                m_PostShaders[i].reset();
            }
            return;
        }
    }
    m_PostReady = true;
    GS_LOG_INFO("Renderer3D(VK): HDR 后处理链 就绪（{} 个全屏着色器，MSAA 1x/2x/4x，可选开关）",
                static_cast<int>(kPostShaderCount));
}

void VKRenderer3D::DestroyPostResources() {
    ReleasePostTargets();
    if (m_Context != nullptr && m_Context->Device() != VK_NULL_HANDLE) {
        const VkDevice device = m_Context->Device();
        VkDescriptorPool pools[kFramesInFlight] = {m_PostPools[0], m_PostPools[1]};
        if (pools[0] != VK_NULL_HANDLE || pools[1] != VK_NULL_HANDLE) {
            m_Context->DeferDestroy([device, pools]() {
                for (VkDescriptorPool pool : pools) {
                    if (pool != VK_NULL_HANDLE) {
                        vkDestroyDescriptorPool(device, pool, nullptr);
                    }
                }
            });
        }
    }
    m_PostPools[0] = VK_NULL_HANDLE;
    m_PostPools[1] = VK_NULL_HANDLE;
    m_PostPoolResetSerial = 0xFFFFFFFFu;
    for (int i = 0; i < kPostShaderCount; ++i) {
        m_PostShaders[i].reset();
    }
    m_PostReady = false;
}

bool VKRenderer3D::CreateHdrSinglePass() {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return false;
    }
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    attachments[1].format = VK_FORMAT_D32_SFLOAT;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depthRef{};
    depthRef.attachment = 1;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;
    subpass.pDepthStencilAttachment = &depthRef;

    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[0].dstStageMask = dependencies[0].srcStageMask;
    dependencies[0].srcAccessMask = 0;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo passInfo{};
    passInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    passInfo.attachmentCount = 2;
    passInfo.pAttachments = attachments;
    passInfo.subpassCount = 1;
    passInfo.pSubpasses = &subpass;
    passInfo.dependencyCount = 2;
    passInfo.pDependencies = dependencies;
    if (!GS_VK_CHECK(vkCreateRenderPass(m_Context->Device(), &passInfo, nullptr, &m_HdrSinglePass),
                     "vkCreateRenderPass(HDR)")) {
        m_HdrSinglePass = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool VKRenderer3D::CreateHdrMsaaPass(int msaaSamples) {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return false;
    }
    // 采样数由本次目标规格显式传入（m_PostSamples 要到建完目标后才更新）。
    const VkSampleCountFlagBits samples = ToSampleFlag(msaaSamples);
    VkAttachmentDescription attachments[3]{};
    // [0] 多重采样颜色：resolve 后内容丢弃。
    attachments[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
    attachments[0].samples = samples;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    // [1] 单采样 resolve 目标（m_HdrResolve）：保留并转只读布局供后处理采样。
    attachments[1].format = VK_FORMAT_R16G16B16A16_SFLOAT;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    // [2] 多重采样深度。
    attachments[2].format = VK_FORMAT_D32_SFLOAT;
    attachments[2].samples = samples;
    attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[2].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[2].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[2].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference resolveRef{};
    resolveRef.attachment = 1;
    resolveRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depthRef{};
    depthRef.attachment = 2;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;
    subpass.pResolveAttachments = &resolveRef;
    subpass.pDepthStencilAttachment = &depthRef;

    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[0].dstStageMask = dependencies[0].srcStageMask;
    dependencies[0].srcAccessMask = 0;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo passInfo{};
    passInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    passInfo.attachmentCount = 3;
    passInfo.pAttachments = attachments;
    passInfo.subpassCount = 1;
    passInfo.pSubpasses = &subpass;
    passInfo.dependencyCount = 2;
    passInfo.pDependencies = dependencies;
    if (!GS_VK_CHECK(vkCreateRenderPass(m_Context->Device(), &passInfo, nullptr, &m_HdrMsaaPass),
                     "vkCreateRenderPass(HDR MSAA)")) {
        m_HdrMsaaPass = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool VKRenderer3D::CreatePostRenderPass() {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return false;
    }
    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;

    // 外部→0：既覆盖「上一 pass 写入本附件 → 本 pass 覆盖写」，也覆盖「上一 pass 采样本附件 → 本 pass 写」；
    // 0→外部：本 pass 写完离开后对后续片段着色器采样可见。
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[0].dstStageMask = dependencies[0].srcStageMask;
    dependencies[0].srcAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    dependencies[0].dstAccessMask = dependencies[0].srcAccessMask;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo passInfo{};
    passInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    passInfo.attachmentCount = 1;
    passInfo.pAttachments = &attachment;
    passInfo.subpassCount = 1;
    passInfo.pSubpasses = &subpass;
    passInfo.dependencyCount = 2;
    passInfo.pDependencies = dependencies;
    if (!GS_VK_CHECK(vkCreateRenderPass(m_Context->Device(), &passInfo, nullptr,
                                        &m_PostRenderPass),
                     "vkCreateRenderPass(后处理)")) {
        m_PostRenderPass = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

void VKRenderer3D::ReleasePostTargets() {
    DestroyPostPipelines();
    std::vector<VkFramebuffer> framebuffers;
    const auto collectFb = [&framebuffers](VkFramebuffer& fb) {
        if (fb != VK_NULL_HANDLE) {
            framebuffers.push_back(fb);
        }
        fb = VK_NULL_HANDLE;
    };
    collectFb(m_HdrSingleFb);
    collectFb(m_HdrMsaaFb);
    collectFb(m_PostPingFb);
    collectFb(m_PostPongFb);
    for (u32 i = 0; i < kBloomLevels; ++i) {
        collectFb(m_BloomDownFb[i]);
    }
    for (u32 i = 0; i < kBloomUpLevels; ++i) {
        collectFb(m_BloomUpFb[i]);
    }
    VkRenderPass passes[3] = {m_HdrSinglePass, m_HdrMsaaPass, m_PostRenderPass};
    m_HdrSinglePass = VK_NULL_HANDLE;
    m_HdrMsaaPass = VK_NULL_HANDLE;
    m_PostRenderPass = VK_NULL_HANDLE;
    VkImage msaaImages[2] = {m_MsaaColorImage, m_MsaaDepthImage};
    VmaAllocation msaaAllocs[2] = {m_MsaaColorAlloc, m_MsaaDepthAlloc};
    VkImageView msaaViews[2] = {m_MsaaColorView, m_MsaaDepthView};
    m_MsaaColorImage = VK_NULL_HANDLE;
    m_MsaaDepthImage = VK_NULL_HANDLE;
    m_MsaaColorAlloc = VK_NULL_HANDLE;
    m_MsaaDepthAlloc = VK_NULL_HANDLE;
    m_MsaaColorView = VK_NULL_HANDLE;
    m_MsaaDepthView = VK_NULL_HANDLE;

    const bool hasNative = !framebuffers.empty() || passes[0] != VK_NULL_HANDLE ||
                           passes[1] != VK_NULL_HANDLE || passes[2] != VK_NULL_HANDLE ||
                           msaaImages[0] != VK_NULL_HANDLE || msaaImages[1] != VK_NULL_HANDLE;
    if (hasNative && m_Context != nullptr && m_Context->Device() != VK_NULL_HANDLE &&
        m_Context->Allocator() != VK_NULL_HANDLE) {
        const VkDevice device = m_Context->Device();
        const VmaAllocator allocator = m_Context->Allocator();
        // 先入队原生对象销毁（framebuffer 引用视图、视图引用图像），再释放 VKTexture（其内部
        // 自行入队的回调排在这之后，保证引用方先销毁）。
        m_Context->DeferDestroy([device, allocator, framebuffers = std::move(framebuffers), passes,
                                 msaaImages, msaaAllocs, msaaViews]() {
            for (VkFramebuffer fb : framebuffers) {
                if (fb != VK_NULL_HANDLE) {
                    vkDestroyFramebuffer(device, fb, nullptr);
                }
            }
            for (VkImageView view : msaaViews) {
                if (view != VK_NULL_HANDLE) {
                    vkDestroyImageView(device, view, nullptr);
                }
            }
            for (u32 i = 0; i < 2; ++i) {
                if (msaaImages[i] != VK_NULL_HANDLE) {
                    vmaDestroyImage(allocator, msaaImages[i], msaaAllocs[i]);
                }
            }
            for (VkRenderPass pass : passes) {
                if (pass != VK_NULL_HANDLE) {
                    vkDestroyRenderPass(device, pass, nullptr);
                }
            }
        });
    }
    m_HdrResolve.reset();
    m_HdrDepth.reset();
    m_PostPing.reset();
    m_PostPong.reset();
    for (u32 i = 0; i < kBloomLevels; ++i) {
        m_BloomDown[i].reset();
    }
    for (u32 i = 0; i < kBloomUpLevels; ++i) {
        m_BloomUp[i].reset();
    }
    m_PostWidth = 0;
    m_PostHeight = 0;
    m_PostSamples = 1;
    m_PostExtent = VkExtent2D{};
}

bool VKRenderer3D::EnsurePostTargets(u32 width, u32 height, int samples) {
    if (m_Context == nullptr || m_Device == nullptr || !m_PostReady || width == 0 || height == 0) {
        return false;
    }
    samples = NormalizeMsaaSamples(samples);
    // 目标规格（尺寸 + MSAA 档）不变直接复用；MSAA>1 用的是 m_HdrMsaaPass/Fb（单采样 pass 为空），
    // 不能拿 m_HdrSinglePass 判存在，否则每帧都会重建整组目标。
    const bool scenePassReady =
        samples > 1 ? (m_HdrMsaaPass != VK_NULL_HANDLE && m_HdrMsaaFb != VK_NULL_HANDLE)
                    : (m_HdrSinglePass != VK_NULL_HANDLE && m_HdrSingleFb != VK_NULL_HANDLE);
    if (m_PostWidth == static_cast<int>(width) && m_PostHeight == static_cast<int>(height) &&
        m_PostSamples == samples && m_HdrResolve != nullptr && m_HdrResolve->IsValid() &&
        m_PostPing != nullptr && m_PostPong != nullptr && scenePassReady &&
        m_PostRenderPass != VK_NULL_HANDLE) {
        return true;
    }
    ReleasePostTargets();

    if (samples > 1) {
        const VkSampleCountFlagBits bits = ToSampleFlag(samples);
        const VkPhysicalDeviceProperties& props = m_Context->DeviceProperties();
        const bool supported = (props.limits.framebufferColorSampleCounts & bits) != 0 &&
                               (props.limits.framebufferDepthSampleCounts & bits) != 0;
        if (!supported) {
            GS_LOG_WARN("Renderer3D(VK): 设备不支持 {}x MSAA（颜色/深度采样），回退 1x", samples);
            samples = 1;
        }
    }

    const VkDevice device = m_Context->Device();
    const VmaAllocator allocator = m_Context->Allocator();
    if (!CreatePostRenderPass() ||
        (samples > 1 ? !CreateHdrMsaaPass(samples) : !CreateHdrSinglePass())) {
        ReleasePostTargets();
        return false;
    }

    TextureDesc colorDesc;
    colorDesc.format = TextureFormat::RGBA16F;
    colorDesc.filter = TextureFilter::Linear;
    colorDesc.wrap = TextureWrap::ClampToEdge;
    const auto createTarget = [&](int w, int h, VkFramebuffer& fbOut) -> std::shared_ptr<VKTexture> {
        auto texture = std::make_shared<VKTexture>(*m_Context, w, h, colorDesc);
        if (!texture->IsValid()) {
            GS_LOG_WARN("Renderer3D(VK): 后处理目标 {}x{} 创建失败", w, h);
            return nullptr;
        }
        VkFramebufferCreateInfo fbInfo{};
        fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbInfo.renderPass = m_PostRenderPass;
        fbInfo.attachmentCount = 1;
        const VkImageView view = texture->ImageView();
        fbInfo.pAttachments = &view;
        fbInfo.width = static_cast<u32>(w);
        fbInfo.height = static_cast<u32>(h);
        fbInfo.layers = 1;
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (!GS_VK_CHECK(vkCreateFramebuffer(device, &fbInfo, nullptr, &fb),
                         "vkCreateFramebuffer(后处理目标)")) {
            return nullptr;
        }
        fbOut = fb;
        return texture;
    };

    m_HdrResolve = std::make_shared<VKTexture>(*m_Context, static_cast<int>(width),
                                               static_cast<int>(height), colorDesc);
    if (!m_HdrResolve->IsValid()) {
        GS_LOG_WARN("Renderer3D(VK): HDR 场景目标 {}x{} 创建失败", width, height);
        ReleasePostTargets();
        return false;
    }

    if (samples > 1) {
        const VkSampleCountFlagBits sampleFlag = ToSampleFlag(samples);
        const auto createMsaaImage = [&](VkFormat format, VkImageUsageFlags usage,
                                         VkImageAspectFlags aspect, VkImage& image,
                                         VmaAllocation& allocation, VkImageView& view) -> bool {
            VkImageCreateInfo imageInfo{};
            imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = format;
            imageInfo.extent = {width, height, 1};
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = sampleFlag;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = usage;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            VmaAllocationCreateInfo vmaInfo{};
            vmaInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            if (!GS_VK_CHECK(vmaCreateImage(allocator, &imageInfo, &vmaInfo, &image, &allocation,
                                            nullptr),
                             "vmaCreateImage(MSAA 场景目标)")) {
                image = VK_NULL_HANDLE;
                allocation = VK_NULL_HANDLE;
                return false;
            }
            VkImageViewCreateInfo viewInfo{};
            viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            viewInfo.image = image;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = format;
            viewInfo.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                   VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
            viewInfo.subresourceRange.aspectMask = aspect;
            viewInfo.subresourceRange.baseMipLevel = 0;
            viewInfo.subresourceRange.levelCount = 1;
            viewInfo.subresourceRange.baseArrayLayer = 0;
            viewInfo.subresourceRange.layerCount = 1;
            if (!GS_VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &view),
                             "vkCreateImageView(MSAA 场景目标)")) {
                view = VK_NULL_HANDLE;
                vmaDestroyImage(allocator, image, allocation);
                image = VK_NULL_HANDLE;
                allocation = VK_NULL_HANDLE;
                return false;
            }
            return true;
        };
        if (!createMsaaImage(VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, m_MsaaColorImage, m_MsaaColorAlloc,
                             m_MsaaColorView) ||
            !createMsaaImage(VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                             VK_IMAGE_ASPECT_DEPTH_BIT, m_MsaaDepthImage, m_MsaaDepthAlloc,
                             m_MsaaDepthView)) {
            GS_LOG_WARN("Renderer3D(VK): MSAA 场景目标创建失败（{}x{} {}x）", width, height,
                        samples);
            ReleasePostTargets();
            return false;
        }
        const VkImageView views[3] = {m_MsaaColorView, m_HdrResolve->ImageView(), m_MsaaDepthView};
        VkFramebufferCreateInfo fbInfo{};
        fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbInfo.renderPass = m_HdrMsaaPass;
        fbInfo.attachmentCount = 3;
        fbInfo.pAttachments = views;
        fbInfo.width = width;
        fbInfo.height = height;
        fbInfo.layers = 1;
        if (!GS_VK_CHECK(vkCreateFramebuffer(device, &fbInfo, nullptr, &m_HdrMsaaFb),
                         "vkCreateFramebuffer(HDR MSAA)")) {
            m_HdrMsaaFb = VK_NULL_HANDLE;
            ReleasePostTargets();
            return false;
        }
    } else {
        TextureDesc depthDesc;
        depthDesc.format = TextureFormat::Depth32F;
        depthDesc.filter = TextureFilter::Nearest;
        depthDesc.wrap = TextureWrap::ClampToEdge;
        m_HdrDepth = std::make_shared<VKTexture>(*m_Context, static_cast<int>(width),
                                                 static_cast<int>(height), depthDesc);
        if (!m_HdrDepth->IsValid()) {
            GS_LOG_WARN("Renderer3D(VK): HDR 深度目标 {}x{} 创建失败", width, height);
            ReleasePostTargets();
            return false;
        }
        const VkImageView views[2] = {m_HdrResolve->ImageView(), m_HdrDepth->ImageView()};
        VkFramebufferCreateInfo fbInfo{};
        fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbInfo.renderPass = m_HdrSinglePass;
        fbInfo.attachmentCount = 2;
        fbInfo.pAttachments = views;
        fbInfo.width = width;
        fbInfo.height = height;
        fbInfo.layers = 1;
        if (!GS_VK_CHECK(vkCreateFramebuffer(device, &fbInfo, nullptr, &m_HdrSingleFb),
                         "vkCreateFramebuffer(HDR)")) {
            m_HdrSingleFb = VK_NULL_HANDLE;
            ReleasePostTargets();
            return false;
        }
    }

    // 全分辨率 ping/pong + Bloom 4 级降采样 / 3 级升采样目标。
    m_PostPing = createTarget(static_cast<int>(width), static_cast<int>(height), m_PostPingFb);
    m_PostPong = createTarget(static_cast<int>(width), static_cast<int>(height), m_PostPongFb);
    if (m_PostPing == nullptr || m_PostPong == nullptr) {
        ReleasePostTargets();
        return false;
    }
    for (u32 level = 0; level < kBloomLevels; ++level) {
        m_BloomDown[level] =
            createTarget(BloomLevelExtent(static_cast<int>(width), level),
                         BloomLevelExtent(static_cast<int>(height), level), m_BloomDownFb[level]);
        if (m_BloomDown[level] == nullptr) {
            ReleasePostTargets();
            return false;
        }
    }
    for (u32 level = 0; level < kBloomUpLevels; ++level) {
        m_BloomUp[level] =
            createTarget(BloomLevelExtent(static_cast<int>(width), level),
                         BloomLevelExtent(static_cast<int>(height), level), m_BloomUpFb[level]);
        if (m_BloomUp[level] == nullptr) {
            ReleasePostTargets();
            return false;
        }
    }

    m_PostWidth = static_cast<int>(width);
    m_PostHeight = static_cast<int>(height);
    m_PostSamples = samples;
    m_PostExtent = VkExtent2D{width, height};
    GS_LOG_INFO("Renderer3D(VK): HDR 目标就绪 {}x{} | MSAA {}x | 中间目标 ping/pong + Bloom 4 级",
                width, height, samples);
    return true;
}

VkPipeline VKRenderer3D::GetOrCreatePostPipeline(VkRenderPass pass, VkFormat format,
                                                 int shaderIndex) {
    for (const PostPipelineEntry& entry : m_PostPipelines) {
        if (entry.pass == pass && entry.format == format && entry.shader == shaderIndex) {
            return entry.pipeline;
        }
    }
    const VkPipeline pipeline = CreatePostPipeline(pass, format, shaderIndex);
    if (pipeline == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    PostPipelineEntry entry;
    entry.pass = pass;
    entry.format = format;
    entry.shader = shaderIndex;
    entry.pipeline = pipeline;
    m_PostPipelines.push_back(entry);
    return pipeline;
}

VkPipeline VKRenderer3D::CreatePostPipeline(VkRenderPass pass, VkFormat format, int shaderIndex) {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE || pass == VK_NULL_HANDLE ||
        shaderIndex < 0 || shaderIndex >= kPostShaderCount || m_PostShaders[shaderIndex] == nullptr) {
        return VK_NULL_HANDLE;
    }
    const VKShader& shader = *m_PostShaders[shaderIndex];

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = shader.VertexModule();
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = shader.FragmentModule();
    stages[1].pName = "main";

    // 全屏三角只用 gl_VertexID，不消费顶点缓冲。
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    inputAssembly.primitiveRestartEnable = VK_FALSE;

    VkViewport dummyViewport{};
    dummyViewport.width = 1.0f;
    dummyViewport.height = 1.0f;
    dummyViewport.minDepth = 0.0f;
    dummyViewport.maxDepth = 1.0f;
    VkRect2D dummyScissor{};
    dummyScissor.extent = {1, 1};
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.pViewports = &dummyViewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = &dummyScissor;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_FALSE;
    rasterizer.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    multisample.sampleShadingEnable = VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_FALSE;
    depthStencil.depthWriteEnable = VK_FALSE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = VK_FALSE;
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.logicOpEnable = VK_FALSE;
    colorBlend.logicOp = VK_LOGIC_OP_COPY;
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendAttachment;

    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = shader.PipelineLayout();
    pipelineInfo.renderPass = pass;
    pipelineInfo.subpass = 0;
    pipelineInfo.basePipelineHandle = VK_NULL_HANDLE;
    pipelineInfo.basePipelineIndex = -1;

    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result = vkCreateGraphicsPipelines(m_Context->Device(), VK_NULL_HANDLE, 1,
                                                      &pipelineInfo, nullptr, &pipeline);
    if (result != VK_SUCCESS) {
        GS_LOG_ERROR("Vulkan: 创建后处理全屏管线失败（着色器 {}，格式 {}）: {} ({})", shaderIndex,
                     FormatName(format), ResultName(result), static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

void VKRenderer3D::DestroyPostPipelines() {
    if (m_PostPipelines.empty()) {
        return;
    }
    if (m_Context != nullptr && m_Context->Device() != VK_NULL_HANDLE) {
        const VkDevice device = m_Context->Device();
        std::vector<VkPipeline> pipelines;
        pipelines.reserve(m_PostPipelines.size());
        for (const PostPipelineEntry& entry : m_PostPipelines) {
            if (entry.pipeline != VK_NULL_HANDLE) {
                pipelines.push_back(entry.pipeline);
            }
        }
        if (!pipelines.empty()) {
            m_Context->DeferDestroy([device, pipelines = std::move(pipelines)]() {
                for (VkPipeline pipeline : pipelines) {
                    vkDestroyPipeline(device, pipeline, nullptr);
                }
            });
        }
    }
    m_PostPipelines.clear();
}

VkDescriptorSet VKRenderer3D::AllocatePostSet(const VKTexture& a, const VKTexture* b) {
    if (m_Context == nullptr || m_Context->Device() == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    const u32 slot = m_Context->FrameSlotIndex() % kFramesInFlight;
    const VkDescriptorSetLayout layout = m_Context->PostSetLayout();
    if (m_PostPools[slot] == VK_NULL_HANDLE || layout == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = m_PostPools[slot];
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!GS_VK_CHECK(vkAllocateDescriptorSets(m_Context->Device(), &allocInfo, &set),
                     "vkAllocateDescriptorSets(后处理)")) {
        return VK_NULL_HANDLE;
    }
    const VkDescriptorImageInfo infoA{a.Sampler(), a.ImageView(), a.SampleLayout()};
    const VkDescriptorImageInfo infoB =
        b != nullptr ? VkDescriptorImageInfo{b->Sampler(), b->ImageView(), b->SampleLayout()}
                     : infoA;
    VkWriteDescriptorSet writes[2]{};
    for (int i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = static_cast<u32>(i);
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = i == 0 ? &infoA : &infoB;
    }
    vkUpdateDescriptorSets(m_Context->Device(), 2, writes, 0, nullptr);
    return set;
}

void VKRenderer3D::RecordPostPass(int shaderIndex, VkFramebuffer framebuffer, u32 width,
                                  u32 height, const VKTexture& srcA, const VKTexture* srcB) {
    if (m_Device == nullptr || m_PostRenderPass == VK_NULL_HANDLE || framebuffer == VK_NULL_HANDLE ||
        width == 0 || height == 0 || shaderIndex < 0 || shaderIndex >= kPostShaderCount ||
        m_PostShaders[shaderIndex] == nullptr) {
        return;
    }
    VkClearValue clear{};
    clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    const VkExtent2D extent{width, height};
    if (!m_Device->BeginOffscreenPass(m_PostRenderPass, VK_FORMAT_R16G16B16A16_SFLOAT,
                                      framebuffer, extent, &clear, 1, false)) {
        return;
    }
    const VkCommandBuffer cmd = m_Device->FrameCommandBuffer();
    const VkPipeline pipeline =
        GetOrCreatePostPipeline(m_PostRenderPass, VK_FORMAT_R16G16B16A16_SFLOAT, shaderIndex);
    const VkDescriptorSet set = AllocatePostSet(srcA, srcB);
    if (cmd != VK_NULL_HANDLE && pipeline != VK_NULL_HANDLE && set != VK_NULL_HANDLE) {
        VKShader& shader = *m_PostShaders[shaderIndex];
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shader.PipelineLayout(), 0, 1,
                                &set, 0, nullptr);
        shader.PushConstants(cmd);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        ++m_Stats.postPasses;
    }
    m_Device->EndOffscreenPass();
}

void VKRenderer3D::RunPostChain() {
    if (m_Context == nullptr || m_Device == nullptr || m_PostRenderPass == VK_NULL_HANDLE ||
        m_HdrResolve == nullptr || m_PostPing == nullptr || m_PostPong == nullptr) {
        return;
    }
    // 当前帧槽的描述符池按帧序号重置一次（BeginFrame 已等过该槽上一轮 GPU 完成）。
    const u32 slot = m_Context->FrameSlotIndex() % kFramesInFlight;
    const u32 serial = m_Context->FrameSerial();
    if (m_PostPools[slot] != VK_NULL_HANDLE && m_PostPoolResetSerial != serial) {
        (void)vkResetDescriptorPool(m_Context->Device(), m_PostPools[slot], 0);
        m_PostPoolResetSerial = serial;
    }

    const PostChainDesc desc = SanitizePostChain(m_PostDesc);
    const PostChainPlan plan = BuildPostChainPlan(desc);
    const VKTexture* current = m_HdrResolve.get();
    const auto nextTarget = [&]() -> std::pair<VKTexture*, VkFramebuffer> {
        if (current == m_PostPing.get()) {
            return {m_PostPong.get(), m_PostPongFb};
        }
        return {m_PostPing.get(), m_PostPingFb};
    };
    const float fullW = static_cast<float>(m_PostWidth);
    const float fullH = static_cast<float>(m_PostHeight);

    for (u32 step = 0; step < plan.count; ++step) {
        switch (plan.steps[step]) {
            case PostEffectType::Bloom: {
                // prefilter：current（全分辨率）→ D[0]
                VKShader& prefilter = *m_PostShaders[kPostPrefilter];
                prefilter.SetVec2("u_TexelSize", glm::vec2{1.0f / fullW, 1.0f / fullH});
                prefilter.SetFloat("u_Threshold", desc.bloom.threshold);
                prefilter.SetFloat("u_Knee", desc.bloom.softKnee);
                RecordPostPass(kPostPrefilter, m_BloomDownFb[0],
                               static_cast<u32>(BloomLevelExtent(m_PostWidth, 0)),
                               static_cast<u32>(BloomLevelExtent(m_PostHeight, 0)), *current,
                               nullptr);
                // down：D[i-1] → D[i]
                for (u32 level = 1; level < kBloomLevels; ++level) {
                    VKShader& down = *m_PostShaders[kPostDown];
                    down.SetVec2("u_TexelSize",
                                 glm::vec2{1.0f / static_cast<float>(m_BloomDown[level - 1]->Width()),
                                           1.0f /
                                               static_cast<float>(m_BloomDown[level - 1]->Height())});
                    RecordPostPass(kPostDown, m_BloomDownFb[level],
                                   static_cast<u32>(m_BloomDown[level]->Width()),
                                   static_cast<u32>(m_BloomDown[level]->Height()),
                                   *m_BloomDown[level - 1], nullptr);
                }
                // up：U[i] = D[i] + 帐篷上采样(下一级)，i = 2,1,0
                for (int level = static_cast<int>(kBloomUpLevels) - 1; level >= 0; --level) {
                    const u32 lu = static_cast<u32>(level);
                    const VKTexture* smaller = (lu + 1 == kBloomUpLevels)
                                                   ? m_BloomDown[kBloomLevels - 1].get()
                                                   : m_BloomUp[lu + 1].get();
                    VKShader& up = *m_PostShaders[kPostUp];
                    up.SetVec2("u_TexelSize",
                               glm::vec2{1.0f / static_cast<float>(m_BloomUp[lu]->Width()),
                                         1.0f / static_cast<float>(m_BloomUp[lu]->Height())});
                    RecordPostPass(kPostUp, m_BloomUpFb[lu],
                                   static_cast<u32>(m_BloomUp[lu]->Width()),
                                   static_cast<u32>(m_BloomUp[lu]->Height()), *m_BloomDown[lu],
                                   smaller);
                }
                // combine：dst = current + U[0] * intensity
                {
                    const auto [dstTex, dstFb] = nextTarget();
                    VKShader& combine = *m_PostShaders[kPostCombine];
                    combine.SetFloat("u_Intensity", desc.bloom.intensity);
                    RecordPostPass(kPostCombine, dstFb, m_PostExtent.width, m_PostExtent.height,
                                   *current, m_BloomUp[0].get());
                    current = dstTex;
                }
                break;
            }
            case PostEffectType::Tonemap: {
                const auto [dstTex, dstFb] = nextTarget();
                VKShader& tonemap = *m_PostShaders[kPostTonemap];
                tonemap.SetFloat("u_Exposure", desc.tonemap.exposure);
                RecordPostPass(kPostTonemap, dstFb, m_PostExtent.width, m_PostExtent.height,
                               *current, nullptr);
                current = dstTex;
                break;
            }
            case PostEffectType::ColorGrading: {
                const auto [dstTex, dstFb] = nextTarget();
                VKShader& grading = *m_PostShaders[kPostGrading];
                grading.SetVec3("u_Lift", desc.grading.lift);
                grading.SetVec3("u_Gamma", desc.grading.gamma);
                grading.SetVec3("u_Gain", desc.grading.gain);
                grading.SetFloat("u_VignetteIntensity", desc.grading.vignetteIntensity);
                grading.SetFloat("u_VignetteSoftness", desc.grading.vignetteSoftness);
                RecordPostPass(kPostGrading, dstFb, m_PostExtent.width, m_PostExtent.height,
                               *current, nullptr);
                current = dstTex;
                break;
            }
            case PostEffectType::FXAA: {
                const auto [dstTex, dstFb] = nextTarget();
                VKShader& fxaa = *m_PostShaders[kPostFxaa];
                fxaa.SetVec2("u_TexelSize", glm::vec2{1.0f / fullW, 1.0f / fullH});
                fxaa.SetFloat("u_EdgeThreshold", desc.fxaa.edgeThreshold);
                RecordPostPass(kPostFxaa, dstFb, m_PostExtent.width, m_PostExtent.height,
                               *current, nullptr);
                current = dstTex;
                break;
            }
        }
    }

    // 末尾 present：恢复调用方 pass（ResumeSuspendedPass 重设其视口），全屏三角写回。
    if (!m_Device->ResumeSuspendedPass()) {
        GS_LOG_WARN("Renderer3D(VK): 恢复调用方渲染通道失败，后处理结果无法写回");
        return;
    }
    const VkRenderPass callerPass = m_Device->CurrentPass();
    const VkFormat callerFormat = m_Device->CurrentPassFormat();
    const VkCommandBuffer cmd = m_Device->FrameCommandBuffer();
    const VkPipeline pipeline = GetOrCreatePostPipeline(callerPass, callerFormat, kPostPresent);
    const VkDescriptorSet set = AllocatePostSet(*current, nullptr);
    if (cmd == VK_NULL_HANDLE || pipeline == VK_NULL_HANDLE || set == VK_NULL_HANDLE) {
        return;
    }
    VKShader& present = *m_PostShaders[kPostPresent];
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, present.PipelineLayout(), 0, 1,
                            &set, 0, nullptr);
    present.PushConstants(cmd);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    ++m_Stats.postPasses;
}

} // namespace

namespace vk {

std::unique_ptr<IRenderer3D> CreateRenderer3D(VKContext& context, VKDevice& device,
                                              const ShaderSource& meshShader,
                                              const ShaderSource* instancedShader,
                                              const ShaderSource* shadowDepthShader,
                                              const ShaderSource* shadowDebugShader,
                                              const Renderer3DPostShaders* postShaders) {
    auto renderer = std::make_unique<VKRenderer3D>(context, device, meshShader, instancedShader,
                                                   shadowDepthShader, shadowDebugShader,
                                                   postShaders);
    if (!renderer->IsValid()) {
        return nullptr;
    }
    return renderer;
}

} // namespace vk

} // namespace gs
