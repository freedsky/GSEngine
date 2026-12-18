#include "render/backend/vk/VKRenderer3D.h"

#include "render/Renderer3D.h"

#include "assets/Image.h"
#include "core/Log.h"
#include "render/Buffer.h"
#include "render/Camera3D.h"
#include "render/Mesh.h"
#include "render/Shader.h"
#include "render/Texture.h"
#include "render/backend/vk/VKBuffer.h"
#include "render/backend/vk/VKDevice.h"
#include "render/backend/vk/VKShader.h"
#include "render/backend/vk/VKTexture.h"

#include <cstddef>
#include <memory>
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

class VKRenderer3D final : public IRenderer3D {
public:
    VKRenderer3D(VKContext& context, VKDevice& device, const ShaderSource& meshShader);
    ~VKRenderer3D() override;

    VKRenderer3D(const VKRenderer3D&) = delete;
    VKRenderer3D& operator=(const VKRenderer3D&) = delete;

    void BeginScene(const Camera3D& camera) override;
    void DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                  const glm::vec4& tint) override;
    void EndScene() override;

    [[nodiscard]] const Renderer3DStats& Stats() const noexcept override { return m_Stats; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

private:
    struct PipelineEntry {
        VkRenderPass pass = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    [[nodiscard]] VkPipeline GetOrCreatePipeline(VkRenderPass pass, VkFormat format,
                                                 const VKVertexArray& vertexArray);
    [[nodiscard]] VkPipeline CreatePipeline(VkRenderPass pass, VkFormat format,
                                            const VKVertexArray& vertexArray);
    void DestroyCachedPipelines();

    VKContext* m_Context = nullptr;
    VKDevice* m_Device = nullptr;

    std::unique_ptr<VKShader> m_Shader;          // Mesh 布局（push constant 144 字节）
    std::shared_ptr<VKTexture> m_WhiteTexture;   // texture == nullptr 时的 1×1 白纹理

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
};

VKRenderer3D::VKRenderer3D(VKContext& context, VKDevice& device, const ShaderSource& meshShader)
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

    // Mesh 布局：set 0 纹理 + push constant { u_ViewProjection, u_Model, u_Tint }。
    m_Shader = std::make_unique<VKShader>(context, meshShader, VKShaderKind::Mesh);
    if (!m_Shader->IsValid()) {
        GS_LOG_ERROR("Renderer3D: 网格着色器创建失败（Vulkan 需要有效 SPIR-V）");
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

    m_PipelineGeneration = context.SwapchainGeneration();
    m_Valid = true;
    GS_LOG_INFO("Renderer3D 已就绪 | 深度测试 + 单方向光 Lambert | 顶点 {} 字节 | Vulkan 管线按目标 pass/格式缓存",
                sizeof(MeshVertex));
}

VKRenderer3D::~VKRenderer3D() {
    // 先延迟销毁管线：管线引用着色器的管道布局，必须在 VKShader 析构把布局交给延迟队列之前入队，
    // 保证同一个延迟队列里按 FIFO 先销毁管线、再销毁布局与着色器模块。
    DestroyCachedPipelines();

    m_WhiteTexture.reset();
    m_Shader.reset();
    m_Device = nullptr;
    m_Context = nullptr;
}

void VKRenderer3D::BeginScene(const Camera3D& camera) {
    if (!m_Valid) {
        return;
    }
    m_ViewProjection = camera.GetViewProjection();
    m_Stats = {};
    m_InScene = true;
}

void VKRenderer3D::DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint) {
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

    // 绑定带深度的离屏 FBO 时 pass 已开着；直接渲染到窗口的默认 pass 没有深度附件，
    // 开启深度测试会产生校验错误，因此在无深度 pass 上拒绝绘制（只告警一次）。
    VkFormat format = VK_FORMAT_UNDEFINED;
    const VkRenderPass pass = m_Device->EnsureDrawPass(&format);
    if (pass == VK_NULL_HANDLE) {
        if (!g_LoggedNoPass) {
            g_LoggedNoPass = true;
            GS_LOG_WARN("Renderer3D: 当前没有可用的渲染通道（不在帧内？），绘制被跳过");
        }
        return;
    }
    if (!m_Device->CurrentPassHasDepth()) {
        if (!g_LoggedNoDepth) {
            g_LoggedNoDepth = true;
            GS_LOG_WARN("Renderer3D: 当前渲染通道没有深度附件（3D 需要 FramebufferDesc::depth=true 的离屏目标），绘制被跳过");
        }
        return;
    }

    const VkPipeline pipeline = GetOrCreatePipeline(pass, format, *vertexArray);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }
    const VkCommandBuffer cmd = m_Device->FrameCommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return;
    }
    const VkBuffer vertexBuffer = vertexArray->CurrentVertexBuffer();
    const VkBuffer indexBuffer = vertexArray->CurrentIndexBuffer();
    if (vertexBuffer == VK_NULL_HANDLE || indexBuffer == VK_NULL_HANDLE) {
        return;
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    // push constant（Mesh 布局）：修正后的 VP + 原样 Model + Tint。
    // 检测到的矩阵与 VKShader 暂存的在同一对象内，PushConstants 一次写入 144 字节。
    m_Shader->SetMat4("u_ViewProjection", m_ClipCorrection * m_ViewProjection);
    m_Shader->SetMat4("u_Model", model);
    m_Shader->SetVec4("u_Tint", tint);
    m_Shader->PushConstants(cmd);

    const VkDeviceSize vertexOffset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &vertexOffset);
    vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);

    // 每物体绑定一次纹理描述符集（set 0 / binding 0）。Renderer3DStats 不含 textureBinds，
    // 所以不做跨 DrawMesh 的去重缓存——单物体一次绑定的语义最清晰。
    const VkDescriptorSet descriptorSet = resolvedTexture->DescriptorSet();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Shader->PipelineLayout(), 0, 1,
                            &descriptorSet, 0, nullptr);

    const u32 indexCount = static_cast<u32>(mesh.IndexCount());
    vkCmdDrawIndexed(cmd, indexCount, 1, 0, 0, 0);

    ++m_Stats.drawCalls;
    m_Stats.triangleCount += mesh.IndexCount() / 3;
}

void VKRenderer3D::EndScene() {
    if (!m_Valid || !m_InScene) {
        return;
    }
    m_InScene = false;
    m_ViewProjection = glm::mat4(1.0f);
}

VkPipeline VKRenderer3D::GetOrCreatePipeline(VkRenderPass pass, VkFormat format,
                                             const VKVertexArray& vertexArray) {
    // 交换链重建后默认 pass 换新句柄（旧 pass/管线已延迟销毁），代数变化时清空本渲染器缓存。
    const u32 generation = m_Context->SwapchainGeneration();
    if (generation != m_PipelineGeneration) {
        DestroyCachedPipelines();
        m_PipelineGeneration = generation;
    }

    for (const PipelineEntry& entry : m_Pipelines) {
        if (entry.pass == pass && entry.format == format) {
            return entry.pipeline;
        }
    }

    // 离屏 FBO 反复 Resize 会让旧 pass 的管线失效但仍在缓存里；与 2D 相同的上限策略。
    constexpr std::size_t kMaxCachedPipelines = 8;
    if (m_Pipelines.size() >= kMaxCachedPipelines) {
        DestroyCachedPipelines();
    }

    const VkPipeline pipeline = CreatePipeline(pass, format, vertexArray);
    if (pipeline == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    PipelineEntry entry;
    entry.pass = pass;
    entry.format = format;
    entry.pipeline = pipeline;
    m_Pipelines.push_back(entry);
    return pipeline;
}

VkPipeline VKRenderer3D::CreatePipeline(VkRenderPass pass, VkFormat format,
                                        const VKVertexArray& vertexArray) {
    if (m_Context == nullptr || m_Device == nullptr || m_Shader == nullptr) {
        return VK_NULL_HANDLE;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = m_Shader->VertexModule();
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = m_Shader->FragmentModule();
    stages[1].pName = "main";

    // 顶点输入：从 Mesh 的 VKVertexArray 属性列表生成（位置 Float3@0、法线 Float3@12、UV Float2@24）。
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    const std::vector<VKVertexAttribute>& vertexAttributes = vertexArray.Attributes();
    if (!vertexAttributes.empty()) {
        VkVertexInputBindingDescription binding{};
        binding.binding = 0;
        binding.stride = vertexAttributes.front().stride;
        binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        bindings.push_back(binding);

        attributes.reserve(vertexAttributes.size());
        for (const VKVertexAttribute& attribute : vertexAttributes) {
            VkVertexInputAttributeDescription description{};
            description.location = attribute.location;
            description.binding = 0;
            description.format = ToVkFormat(attribute.type, attribute.normalized);
            description.offset = static_cast<u32>(attribute.offset);
            attributes.push_back(description);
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

    // 3D 核心：深度测试 + 深度写入，LESS（Vulkan NDC z ∈ [0,1]，越小越近）。
    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;

    // 不透明阶段：混合关闭（与 GL BeginScene 的 glDisable(GL_BLEND) 对应）。
    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = VK_FALSE;
    blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
    blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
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
    pipelineInfo.layout = m_Shader->PipelineLayout();
    pipelineInfo.renderPass = pass;
    pipelineInfo.subpass = 0;
    pipelineInfo.basePipelineHandle = VK_NULL_HANDLE;
    pipelineInfo.basePipelineIndex = -1;

    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result = vkCreateGraphicsPipelines(m_Context->Device(), VK_NULL_HANDLE, 1,
                                                      &pipelineInfo, nullptr, &pipeline);
    if (result != VK_SUCCESS) {
        GS_LOG_ERROR("Vulkan: 创建 3D 图形管线失败（格式 {}）: {} ({})", FormatName(format),
                     ResultName(result), static_cast<int>(result));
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
                                              const ShaderSource& meshShader) {
    auto renderer = std::make_unique<VKRenderer3D>(context, device, meshShader);
    if (!renderer->IsValid()) {
        return nullptr;
    }
    return renderer;
}

} // namespace vk

} // namespace gs
