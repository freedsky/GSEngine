#include "render/backend/vk/VKRenderer3D.h"

#include "render/Renderer3D.h"

#include "assets/Image.h"
#include "core/Log.h"
#include "render/Buffer.h"
#include "render/Camera3D.h"
#include "render/InstanceBatch.h"
#include "render/Mesh.h"
#include "render/Shader.h"
#include "render/Texture.h"
#include "render/backend/vk/VKBuffer.h"
#include "render/backend/vk/VKDevice.h"
#include "render/backend/vk/VKShader.h"
#include "render/backend/vk/VKTexture.h"

#include <cstddef>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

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

class VKRenderer3D final : public IRenderer3D {
public:
    VKRenderer3D(VKContext& context, VKDevice& device, const ShaderSource& meshShader,
                 const ShaderSource* instancedShader);
    ~VKRenderer3D() override;

    VKRenderer3D(const VKRenderer3D&) = delete;
    VKRenderer3D& operator=(const VKRenderer3D&) = delete;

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
    // UI 3D 状态（接线自 Renderer3DFactory::CreateUIRenderer3D）：
    //   alpha 混合开（SRC_ALPHA / ONE_MINUS_SRC_ALPHA）、深度写关、深度比较切 LEQUAL；
    //   管线状态在 Vulkan 里是烘焙的，变更时清空管线缓存按新状态重建。
    void SetAlphaBlend(bool enabled) override;
    void SetDepthWrite(bool enabled) override;

    [[nodiscard]] const Renderer3DStats& Stats() const noexcept override { return m_Stats; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

private:
    struct PipelineEntry {
        VkRenderPass pass = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        bool instanced = false;
        bool blend = false;
        bool depthWrite = true;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    // 解析当前 pass / 颜色格式 / 命令缓冲并校验深度附件；失败告警一次并返回 false。
    [[nodiscard]] bool EnsureDrawTarget(VkRenderPass& pass, VkFormat& format,
                                        VkCommandBuffer& cmd);
    [[nodiscard]] VkPipeline GetOrCreatePipeline(VkRenderPass pass, VkFormat format,
                                                 const VKVertexArray& vertexArray, bool instanced);
    [[nodiscard]] VkPipeline CreatePipeline(VkRenderPass pass, VkFormat format,
                                            const VKVertexArray& vertexArray, bool instanced);
    void DestroyCachedPipelines();

    void FlushPending();
    void Enqueue(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                 const glm::vec4& tint, const Rect& uv);
    void DrawSingle(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                    const glm::vec4& tint, const Rect& uv, VkRenderPass pass, VkFormat format,
                    VkCommandBuffer cmd);
    // 返回 false 表示实例化路径不可用（未配置/变体或管线创建失败），调用方退回逐物体绘制。
    [[nodiscard]] bool DrawInstancedBatch(const Mesh& mesh, const ITexture* texture,
                                          VkRenderPass pass, VkFormat format, VkCommandBuffer cmd,
                                          u32 firstInstance, u32 instanceCount);
    // 为某个 Mesh 的 VAO 构建（并缓存）带实例属性的 VAO 变体。返回 nullptr 表示失败。
    [[nodiscard]] VKVertexArray* GetInstancedArray(const Mesh& mesh);

    VKContext* m_Context = nullptr;
    VKDevice* m_Device = nullptr;

    std::unique_ptr<VKShader> m_Shader;            // Mesh/UI 布局（144 / 160 字节 push constant）
    std::unique_ptr<VKShader> m_InstancedShader;   // 可选：MeshInstanced 布局（64 字节）
    std::shared_ptr<VKTexture> m_WhiteTexture;     // texture == nullptr 时的 1×1 白纹理
    std::shared_ptr<IVertexBuffer> m_InstanceBuffer;   // Dynamic：每帧整块上传实例数据

    // key = Mesh 自带 VAO（每个 Mesh 唯一）；value = 带实例属性/实例缓冲引用的变体 VAO。
    std::unordered_map<const IVertexArray*, std::shared_ptr<VKVertexArray>> m_InstancedArrays;

    std::vector<PendingMeshDraw> m_Pending;
    u64 m_NextSequence = 0;

    std::vector<PipelineEntry> m_Pipelines;
    // GL 约定（NDC y 向上、z ∈ [-1,1]）→ Vulkan 约定（NDC y 向下、z ∈ [0,1]）的修正矩阵：
    //   y' = -y；z' = 0.5*z + 0.5*w。只左乘到 u_ViewProjection 上（模型矩阵不动），
    //   公共 Camera3D 与着色器顶点数据保持纯 GL 约定，和 VKRenderer2D 的 flipY 同一个思路。
    glm::mat4 m_ClipCorrection{1.0f};
    glm::mat4 m_ViewProjection{1.0f};

    Renderer3DStats m_Stats;
    u32 m_PipelineGeneration = 0;
    bool m_Valid = false;
    bool m_InScene = false;
    bool m_BatchingEnabled = true;
    bool m_AlphaBlend = false;
    bool m_DepthWrite = true;
    bool m_IsUiShader = false; // ui 着色器才有 u_UvRect；mesh 着色器不写该 uniform
};

VKRenderer3D::VKRenderer3D(VKContext& context, VKDevice& device, const ShaderSource& meshShader,
                           const ShaderSource* instancedShader)
    : m_Context(&context), m_Device(&device) {
    m_ClipCorrection[1][1] = -1.0f;
    m_ClipCorrection[2][2] = 0.5f;
    m_ClipCorrection[3][2] = 0.5f;

    if (context.DeviceProperties().limits.maxPushConstantsSize < kMeshPushConstantBytes) {
        GS_LOG_ERROR("Renderer3D: 设备 maxPushConstantsSize={} 小于 3D 布局所需的 {} 字节",
                     context.DeviceProperties().limits.maxPushConstantsSize,
                     kMeshPushConstantBytes);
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

    m_PipelineGeneration = context.SwapchainGeneration();
    m_Valid = true;
    GS_LOG_INFO(
        "Renderer3D 已就绪 | {} | Vulkan 管线按目标 pass/格式/状态缓存 | 自动合批 {}",
        m_IsUiShader ? "UI 着色器（alpha 混合 / 深度写关 / LEQUAL）"
                     : "深度测试 + 单方向光 Lambert",
        m_InstancedShader ? "开（实例化管线）" : "关（逐物体绘制）");
}

VKRenderer3D::~VKRenderer3D() {
    // 先延迟销毁管线：管线引用着色器的管道布局，必须在 VKShader 析构把布局交给延迟队列之前入队，
    // 保证同一个延迟队列里按 FIFO 先销毁管线、再销毁布局与着色器模块。
    DestroyCachedPipelines();

    // 变体 VAO 持有实例缓冲的 shared_ptr，先清变体再释放实例缓冲。
    m_InstancedArrays.clear();
    m_InstanceBuffer.reset();
    m_WhiteTexture.reset();
    m_InstancedShader.reset();
    m_Shader.reset();
    m_Device = nullptr;
    m_Context = nullptr;
}

void VKRenderer3D::SetBatching(bool enabled) {
    m_BatchingEnabled = enabled;
}

void VKRenderer3D::SetAlphaBlend(bool enabled) {
    if (m_AlphaBlend == enabled) {
        return;
    }
    m_AlphaBlend = enabled;
    DestroyCachedPipelines(); // 混合/深度比较状态烘焙在管线里，旧管线作废
}

void VKRenderer3D::SetDepthWrite(bool enabled) {
    if (m_DepthWrite == enabled) {
        return;
    }
    m_DepthWrite = enabled;
    DestroyCachedPipelines();
}

void VKRenderer3D::BeginScene(const Camera3D& camera) {
    if (!m_Valid) {
        return;
    }
    m_ViewProjection = camera.GetViewProjection();
    m_Stats = {};
    m_Pending.clear();
    m_NextSequence = 0;
    m_InScene = true;
}

void VKRenderer3D::DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint) {
    Enqueue(mesh, texture, model, tint, Rect{0.0f, 0.0f, 1.0f, 1.0f});
}

void VKRenderer3D::DrawMeshUV(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                              const glm::vec4& tint, const Rect& uvRect) {
    Enqueue(mesh, texture, model, tint, uvRect);
}

void VKRenderer3D::Enqueue(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                           const glm::vec4& tint, const Rect& uv) {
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

void VKRenderer3D::DrawSingle(const Mesh& mesh, const ITexture* texture, const glm::mat4& model,
                              const glm::vec4& tint, const Rect& uv, VkRenderPass pass,
                              VkFormat format, VkCommandBuffer cmd) {
    if (!mesh.IsValid() || texture == nullptr || cmd == VK_NULL_HANDLE) {
        return;
    }
    const auto* vertexArray = dynamic_cast<const VKVertexArray*>(mesh.VertexArray());
    const auto* vkTexture = dynamic_cast<const VKTexture*>(texture);
    if (vertexArray == nullptr || vkTexture == nullptr || !vkTexture->IsValid()) {
        return;
    }
    const VkPipeline pipeline = GetOrCreatePipeline(pass, format, *vertexArray, false);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    const VkBuffer vertexBuffer = vertexArray->CurrentVertexBuffer();
    const VkBuffer indexBuffer = vertexArray->CurrentIndexBuffer();
    if (vertexBuffer == VK_NULL_HANDLE || indexBuffer == VK_NULL_HANDLE) {
        return;
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    // push constant：修正后的 VP + 原样 Model + Tint（UI 着色器再追加逐字形 u_UvRect）。
    m_Shader->SetMat4("u_ViewProjection", m_ClipCorrection * m_ViewProjection);
    m_Shader->SetMat4("u_Model", model);
    m_Shader->SetVec4("u_Tint", tint);
    if (m_IsUiShader) {
        m_Shader->SetVec4("u_UvRect", glm::vec4{uv.x, uv.y, uv.width, uv.height});
    }
    m_Shader->PushConstants(cmd);

    const VkDeviceSize vertexOffset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &vertexOffset);
    vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);

    // 每物体绑定一次纹理描述符集（set 0 / binding 0）。
    const VkDescriptorSet descriptorSet = vkTexture->DescriptorSet();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Shader->PipelineLayout(), 0, 1,
                            &descriptorSet, 0, nullptr);

    const u32 indexCount = static_cast<u32>(mesh.IndexCount());
    vkCmdDrawIndexed(cmd, indexCount, 1, 0, 0, 0);

    ++m_Stats.drawCalls;
    ++m_Stats.instancesDrawn;
    m_Stats.triangleCount += mesh.IndexCount() / 3;
}

bool VKRenderer3D::DrawInstancedBatch(const Mesh& mesh, const ITexture* texture, VkRenderPass pass,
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
    const VkPipeline pipeline = GetOrCreatePipeline(pass, format, *variant, true);
    if (pipeline == VK_NULL_HANDLE) {
        return false;
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    // MeshInstanced 布局：push constant 仅修正后的 u_ViewProjection（64 字节，顶点阶段）。
    m_InstancedShader->SetMat4("u_ViewProjection", m_ClipCorrection * m_ViewProjection);
    m_InstancedShader->PushConstants(cmd);

    const VkDescriptorSet descriptorSet = vkTexture->DescriptorSet();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            m_InstancedShader->PipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);

    // 绑定 binding 0 顶点 / binding 1 实例（每实例步进）与索引，firstInstance 定位本批起点。
    variant->DrawInstanced(instanceCount, firstInstance);

    ++m_Stats.drawCalls;
    ++m_Stats.instancedDraws;
    m_Stats.instancesDrawn += instanceCount;
    m_Stats.triangleCount += mesh.IndexCount() / 3 * instanceCount;
    return true;
}

void VKRenderer3D::FlushPending() {
    std::vector<PendingMeshDraw> draws = std::move(m_Pending);
    m_Pending.clear();
    if (draws.empty()) {
        m_Stats.savedDraws = 0;
        return;
    }
    m_Stats.submittedDraws = draws.size();

    VkRenderPass pass = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (!EnsureDrawTarget(pass, format, cmd)) {
        m_Stats.savedDraws = m_Stats.submittedDraws > m_Stats.drawCalls
                                 ? m_Stats.submittedDraws - m_Stats.drawCalls
                                 : 0;
        return;
    }

    const bool canBatch = m_BatchingEnabled && m_InstancedShader != nullptr &&
                          m_InstanceBuffer != nullptr && !m_IsUiShader;
    if (!canBatch) {
        for (const PendingMeshDraw& draw : draws) {
            if (draw.mesh == nullptr || draw.texture == nullptr) {
                continue;
            }
            DrawSingle(*draw.mesh, draw.texture, draw.model, draw.tint, draw.uv, pass, format, cmd);
        }
        m_Stats.savedDraws = m_Stats.submittedDraws > m_Stats.drawCalls
                                 ? m_Stats.submittedDraws - m_Stats.drawCalls
                                 : 0;
        return;
    }

    BatchBuildResult built = MeshBatchBuilder::Build(std::move(draws));

    // 扁平化上传布局在公共层算一次（GL / VK 共用），避免两后端各写一份导致漂移；
    // Vulkan 用 firstInstanceByBatch 作 vkCmdDrawIndexed 的 firstInstance。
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
        if (batch.mesh == nullptr || batch.texture == nullptr || batch.instances.empty()) {
            continue;
        }
        if (batch.instances.size() >= 2 && uploaded &&
            DrawInstancedBatch(*batch.mesh, batch.texture, pass, format, cmd,
                               plan.firstInstanceByBatch[i],
                               static_cast<u32>(batch.instances.size()))) {
            continue;
        }
        // 单实例批或实例化路径不可用：走原逐物体管线（画面与合批前完全一致）。
        for (const MeshInstance& instance : batch.instances) {
            DrawSingle(*batch.mesh, batch.texture, instance.model, instance.tint,
                       Rect{0.0f, 0.0f, 1.0f, 1.0f}, pass, format, cmd);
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
    FlushPending();
    m_ViewProjection = glm::mat4(1.0f);
}

VkPipeline VKRenderer3D::GetOrCreatePipeline(VkRenderPass pass, VkFormat format,
                                             const VKVertexArray& vertexArray, bool instanced) {
    // 交换链重建后默认 pass 换新句柄（旧 pass/管线已延迟销毁），代数变化时清空本渲染器缓存。
    const u32 generation = m_Context->SwapchainGeneration();
    if (generation != m_PipelineGeneration) {
        DestroyCachedPipelines();
        m_PipelineGeneration = generation;
    }

    for (const PipelineEntry& entry : m_Pipelines) {
        if (entry.pass == pass && entry.format == format && entry.instanced == instanced &&
            entry.blend == m_AlphaBlend && entry.depthWrite == m_DepthWrite) {
            return entry.pipeline;
        }
    }

    // 离屏 FBO 反复 Resize 会让旧 pass 的管线失效但仍在缓存里；与 2D 相同的上限策略。
    constexpr std::size_t kMaxCachedPipelines = 8;
    if (m_Pipelines.size() >= kMaxCachedPipelines) {
        DestroyCachedPipelines();
    }

    const VkPipeline pipeline = CreatePipeline(pass, format, vertexArray, instanced);
    if (pipeline == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    PipelineEntry entry;
    entry.pass = pass;
    entry.format = format;
    entry.instanced = instanced;
    entry.blend = m_AlphaBlend;
    entry.depthWrite = m_DepthWrite;
    entry.pipeline = pipeline;
    m_Pipelines.push_back(entry);
    return pipeline;
}

VkPipeline VKRenderer3D::CreatePipeline(VkRenderPass pass, VkFormat format,
                                        const VKVertexArray& vertexArray, bool instanced) {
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
    //   binding 0 = Mesh 顶点属性（VK_VERTEX_INPUT_RATE_VERTEX）；
    //   binding 1 = 实例属性（VK_VERTEX_INPUT_RATE_INSTANCE，location 3..7，仅实例化管线）。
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
            // UI 着色器只用位置(0) + UV(2)，不消费法线(1)；Vulkan 校验层会告警
            // "Vertex attribute at location 1 not consumed by vertex shader"，这里不为 UI
            // 管线声明该属性（共享的 UI 单位四边形网格仍带法线数据，只是不绑定进管线）。
            if (m_IsUiShader && attribute.location == 1) {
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
    // 关闭背面剔除：与 GL 侧一致，也不受投影 y 翻转后的绕序影响。
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_FALSE;
    rasterizer.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    multisample.sampleShadingEnable = VK_FALSE;

    // 3D 核心：深度测试开；写入/比较按状态（默认写深度 + LESS；UI 透明队列：不写深度 +
    // LEQUAL，与 GL 的 glDepthMask/glDepthFunc 约定一一对应）。Vulkan NDC z ∈ [0,1]，越小越近。
    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = m_DepthWrite ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = m_AlphaBlend ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_LESS;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;

    // 颜色混合：不透明阶段关闭（与 GL BeginScene 的 glDisable(GL_BLEND) 对应）；
    // UI 阶段开启 SRC_ALPHA / ONE_MINUS_SRC_ALPHA（RGBA 同 GL glBlendFunc）。
    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = m_AlphaBlend ? VK_TRUE : VK_FALSE;
    if (m_AlphaBlend) {
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    } else {
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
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
}

} // namespace

namespace vk {

std::unique_ptr<IRenderer3D> CreateRenderer3D(VKContext& context, VKDevice& device,
                                              const ShaderSource& meshShader,
                                              const ShaderSource* instancedShader) {
    auto renderer = std::make_unique<VKRenderer3D>(context, device, meshShader, instancedShader);
    if (!renderer->IsValid()) {
        return nullptr;
    }
    return renderer;
}

} // namespace vk

} // namespace gs
