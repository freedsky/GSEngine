#include "render/backend/vk/VKRenderer2D.h"

#include "render/Renderer2D.h"

#include "assets/Image.h"
#include "core/Log.h"
#include "render/Buffer.h"
#include "render/Camera2D.h"
#include "render/Shader.h"
#include "render/SpriteBatch.h"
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

// 属性 location 必须与 sprite.vert 里的 layout(location = N) 一致。
constexpr u32 kPositionLocation = 0;
constexpr u32 kUvLocation = 1;
constexpr u32 kColorLocation = 2;

// ShaderDataType → Vulkan 顶点属性格式。
// UByte4 用 R8G8B8A8_UNORM 硬件自动归一化到 0..1，等价 GL 的 normalized=true。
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
bool g_LoggedSubmitFail = false;
bool g_LoggedNoPass = false;
bool g_LoggedInvalidTexture = false;

class VKRenderer2D final : public IRenderer2D {
public:
    VKRenderer2D(VKContext& context, VKDevice& device, const ShaderSource& spriteShader);
    ~VKRenderer2D() override;

    VKRenderer2D(const VKRenderer2D&) = delete;
    VKRenderer2D& operator=(const VKRenderer2D&) = delete;

    void BeginScene(const Camera2D& camera) override;
    void DrawSprite(const Sprite& sprite) override;
    void DrawQuad(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color,
                  u8 layer, u16 order) override;
    u16 AllocateOrderRange(u16 count) override;
    void EndScene() override;

    [[nodiscard]] const Renderer2DStats& Stats() const noexcept override { return m_Stats; }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

private:
    struct PipelineEntry {
        VkRenderPass pass = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    void SubmitOrFlush(const Sprite& sprite);
    void FlushBatch();
    void UploadVertices();
    void DrawCommands();

    [[nodiscard]] VkPipeline GetOrCreatePipeline(VkRenderPass pass, VkFormat format);
    [[nodiscard]] VkPipeline CreatePipeline(VkRenderPass pass, VkFormat format);
    void DestroyCachedPipelines();

    VKContext* m_Context = nullptr;
    VKDevice* m_Device = nullptr;

    std::unique_ptr<VKShader> m_Shader;
    std::shared_ptr<VKTexture> m_WhiteTexture;

    std::shared_ptr<VKVertexBuffer> m_VertexBuffer;
    std::shared_ptr<VKIndexBuffer> m_IndexBuffer;
    std::shared_ptr<VKVertexArray> m_VertexArray;

    SpriteBatch m_Batch;
    std::vector<PipelineEntry> m_Pipelines;

    glm::mat4 m_ViewProjection{1.0f};
    Renderer2DStats m_Stats;
    u32 m_NextOrder = 0;
    // 一帧内可能有多次冲批（主场景一批、HUD 一批……）：每批顶点按偏移追加到帧槽的
    // 动态顶点缓冲，不能每批都从 0 覆盖——命令缓冲引用的是缓冲句柄而不是数据副本。
    u32 m_FrameSerial = 0;
    std::size_t m_FrameVertexCursor = 0;
    std::size_t m_BatchVertexOffset = 0;
    bool m_BatchUploadOk = true;
    // 管线缓存对应的交换链代数：重建后默认 pass 换新句柄，旧管线虽然仍兼容，
    // 但缓存键里的 pass 已经过期；代数一变就整体延迟销毁重建，避免反复 resize 时缓存增长。
    u32 m_PipelineGeneration = 0;
    bool m_Valid = false;
    bool m_InScene = false;
};

VKRenderer2D::VKRenderer2D(VKContext& context, VKDevice& device, const ShaderSource& spriteShader)
    : m_Context(&context), m_Device(&device) {
    m_Shader = std::make_unique<VKShader>(context, spriteShader);
    if (!m_Shader->IsValid()) {
        GS_LOG_ERROR("Renderer2D: 精灵着色器创建失败（Vulkan 需要有效 SPIR-V）");
        m_Shader.reset();
        return;
    }

    // 1×1 白纹理：与 GL 相同的 Nearest / ClampToEdge 约定（理由见 GLRenderer2D.cpp）。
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
        GS_LOG_ERROR("Renderer2D: 1x1 白纹理创建失败");
        m_WhiteTexture.reset();
        m_Shader.reset();
        return;
    }

    m_VertexArray = CreateVertexArray(context);
    m_VertexBuffer = CreateVertexBuffer(context, BufferUsage::Dynamic);   // 每帧重传
    m_IndexBuffer = CreateIndexBuffer(context, BufferUsage::Static);      // 一次生成、永不修改
    if (!m_VertexArray || !m_VertexBuffer || !m_IndexBuffer) {
        GS_LOG_ERROR("Renderer2D: 缓冲创建失败");
        m_VertexArray.reset();
        m_IndexBuffer.reset();
        m_VertexBuffer.reset();
        m_WhiteTexture.reset();
        m_Shader.reset();
        return;
    }

    m_VertexArray->SetVertexBuffer(m_VertexBuffer);
    m_VertexArray->SetIndexBuffer(m_IndexBuffer);

    const u32 stride = static_cast<u32>(sizeof(SpriteVertex));
    m_VertexArray->AddAttribute(kPositionLocation, ShaderDataType::Float2, false, stride,
                                offsetof(SpriteVertex, position));
    m_VertexArray->AddAttribute(kUvLocation, ShaderDataType::Float2, false, stride,
                                offsetof(SpriteVertex, uv));
    m_VertexArray->AddAttribute(kColorLocation, ShaderDataType::UByte4, true, stride,
                                offsetof(SpriteVertex, color));

    // 索引与精灵内容无关，整份上传一次（设备本地缓冲，经一次性提交拷贝）。
    m_IndexBuffer->SetData(m_Batch.Indices().data(), m_Batch.Indices().size());
    if (m_IndexBuffer->CurrentBuffer() == VK_NULL_HANDLE ||
        m_IndexBuffer->Count() != m_Batch.Indices().size()) {
        GS_LOG_ERROR("Renderer2D: 索引缓冲上传失败");
        m_VertexArray.reset();
        m_IndexBuffer.reset();
        m_VertexBuffer.reset();
        m_WhiteTexture.reset();
        m_Shader.reset();
        return;
    }

    m_PipelineGeneration = context.SwapchainGeneration();
    m_Valid = true;
    GS_LOG_INFO("Renderer2D 已就绪 | 单批上限 {} 四边形 | 顶点 {} 字节 | Vulkan 管线按目标 pass/格式缓存",
                SpriteBatch::kMaxQuads, sizeof(SpriteVertex));
}

VKRenderer2D::~VKRenderer2D() {
    // 先延迟销毁管线：管线引用着色器的管道布局，必须在 VKShader 析构把布局交给延迟队列之前入队，
    // 保证同一个延迟队列里按 FIFO 先销毁管线、再销毁布局与着色器模块。
    DestroyCachedPipelines();

    m_VertexArray.reset();
    m_IndexBuffer.reset();
    m_VertexBuffer.reset();
    m_WhiteTexture.reset();
    m_Shader.reset();
    m_Device = nullptr;
    m_Context = nullptr;
}

void VKRenderer2D::BeginScene(const Camera2D& camera) {
    if (!m_Valid) {
        return;
    }
    m_ViewProjection = camera.GetViewProjection();
    m_Batch.Begin();
    m_Stats = {};
    m_NextOrder = 0;
    m_InScene = true;
}

void VKRenderer2D::SubmitOrFlush(const Sprite& sprite) {
    const u32 used = static_cast<u32>(sprite.order) + 1u;
    if (used > m_NextOrder) {
        m_NextOrder = used;
    }

    // 与 GL 版一致：先判断是否已满再提交，超单批的自动冲批路径不触发
    // SpriteBatch::Submit 满溢的误报 ERROR。
    if (m_Batch.Count() < SpriteBatch::kMaxQuads && m_Batch.Submit(sprite)) {
        return;
    }

    FlushBatch();
    if (!m_Batch.Submit(sprite)) {
        if (!g_LoggedSubmitFail) {
            GS_LOG_ERROR("Renderer2D: 冲批后仍无法提交，精灵被丢弃");
            g_LoggedSubmitFail = true;
        }
    }
}

void VKRenderer2D::DrawSprite(const Sprite& sprite) {
    if (!m_Valid) {
        return;
    }
    if (!m_InScene) {
        if (!g_LoggedNotInScene) {
            GS_LOG_WARN("Renderer2D: DrawSprite 在 BeginScene/EndScene 之外调用，已忽略");
            g_LoggedNotInScene = true;
        }
        return;
    }
    if (!(sprite.size.x > 0.0f) || !(sprite.size.y > 0.0f)) {
        return;
    }

    Sprite resolved = sprite;
    if (resolved.texture == nullptr) {
        resolved.texture = m_WhiteTexture.get();
    }
    SubmitOrFlush(resolved);
}

void VKRenderer2D::DrawQuad(const glm::vec2& center, const glm::vec2& size, const glm::vec4& color,
                            u8 layer, u16 order) {
    Sprite quad;
    quad.texture = m_WhiteTexture.get();
    quad.position = center;
    quad.size = size;
    quad.uv = {0.0f, 0.0f, 1.0f, 1.0f};
    quad.tint = color;
    quad.layer = layer;
    quad.order = order;
    DrawSprite(quad);
}

u16 VKRenderer2D::AllocateOrderRange(u16 count) {
    constexpr u32 kLimit = 0xFFFFu;

    if (m_NextOrder >= kLimit) {
        static bool g_LoggedOrderExhausted = false;
        if (!g_LoggedOrderExhausted) {
            g_LoggedOrderExhausted = true;
            GS_LOG_WARN("Renderer2D: 本场景 order 已用尽（{}），后续元素共用末尾 order", kLimit);
        }
        return static_cast<u16>(kLimit);
    }

    const u32 base = m_NextOrder;
    const u32 end = base + count;
    m_NextOrder = (end > kLimit) ? kLimit : end;
    return static_cast<u16>(base);
}

void VKRenderer2D::UploadVertices() {
    m_BatchUploadOk = true;
    const std::vector<SpriteVertex>& vertices = m_Batch.Vertices();
    if (vertices.empty()) {
        return;
    }
    if (m_Context == nullptr || m_VertexBuffer == nullptr) {
        m_BatchUploadOk = false;
        return;
    }

    // 换帧（帧序号变化）时归零追加游标：该帧槽上一轮的绘制已在 WaitFrameSlot 等完。
    const u32 serial = m_Context->FrameSerial();
    if (serial != m_FrameSerial) {
        m_FrameSerial = serial;
        m_FrameVertexCursor = 0;
    }

    static_assert(sizeof(SpriteVertex) % 4 == 0, "顶点大小需 4 字节对齐以保证缓冲偏移合法");
    const std::size_t bytes = vertices.size() * sizeof(SpriteVertex);
    const std::size_t offset = m_FrameVertexCursor;
    if (!m_VertexBuffer->SetDataAt(offset, vertices.data(), bytes)) {
        if (!g_LoggedSubmitFail) {
            g_LoggedSubmitFail = true;
            GS_LOG_ERROR("Renderer2D: 顶点缓冲写入失败（偏移 {}，{} 字节），本批绘制被跳过", offset,
                         bytes);
        }
        m_BatchUploadOk = false;
        return;
    }
    m_BatchVertexOffset = offset;
    m_FrameVertexCursor += bytes;
}

void VKRenderer2D::DrawCommands() {
    if (!m_Valid || m_Context == nullptr || m_Device == nullptr) {
        return;
    }
    if (m_Batch.Commands().empty() || !m_BatchUploadOk) {
        return;
    }

    // 直接渲染到窗口时，第一次绘制前可能还没开默认 pass（Clear 尚未被调用）：
    // EnsureDrawPass 会惰性开启；这里拿到当前 pass 句柄与颜色格式用于管线缓存。
    VkFormat format = VK_FORMAT_UNDEFINED;
    const VkRenderPass pass = m_Device->EnsureDrawPass(&format);
    if (pass == VK_NULL_HANDLE) {
        if (!g_LoggedNoPass) {
            g_LoggedNoPass = true;
            GS_LOG_WARN("Renderer2D: 当前没有可用的渲染通道（不在帧内？），本批绘制被跳过");
        }
        return;
    }

    const VkPipeline pipeline = GetOrCreatePipeline(pass, format);
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }

    const VkCommandBuffer cmd = m_Device->FrameCommandBuffer();
    if (cmd == VK_NULL_HANDLE) {
        return;
    }

    const VkBuffer vbo = m_VertexBuffer->CurrentBuffer();
    const VkBuffer ibo = m_IndexBuffer->CurrentBuffer();
    if (vbo == VK_NULL_HANDLE || ibo == VK_NULL_HANDLE) {
        return;
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    // Camera2D 的投影是 GL 约定（NDC y 向上），Vulkan NDC y 向下：
    // 左乘 diag(1,-1,1,1) 翻转 Y，顶点数据与相机保持完全不变。
    glm::mat4 flipY{1.0f};
    flipY[1][1] = -1.0f;
    m_Shader->SetMat4("u_ViewProjection", flipY * m_ViewProjection);
    m_Shader->PushConstants(cmd);

    // 本批顶点位于槽缓冲的追加偏移处（索引仍从本批第 0 个顶点开始）。
    const VkDeviceSize vertexOffset = static_cast<VkDeviceSize>(m_BatchVertexOffset);
    vkCmdBindVertexBuffers(cmd, 0, 1, &vbo, &vertexOffset);
    vkCmdBindIndexBuffer(cmd, ibo, 0, VK_INDEX_TYPE_UINT32);

    const VkPipelineLayout layout = m_Shader->PipelineLayout();
    const VKTexture* boundTexture = nullptr;
    for (const SpriteDrawCommand& command : m_Batch.Commands()) {
        const auto* texture = dynamic_cast<const VKTexture*>(command.texture);
        if (texture == nullptr || !texture->IsValid()) {
            if (!g_LoggedInvalidTexture) {
                g_LoggedInvalidTexture = true;
                GS_LOG_ERROR("Renderer2D: 绘制命令引用了非 Vulkan 纹理或无效纹理，该命令被跳过");
            }
            continue;
        }

        if (texture != boundTexture) {
            const VkDescriptorSet set = texture->DescriptorSet();
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0,
                                    nullptr);
            boundTexture = texture;
            ++m_Stats.textureBinds;
        }

        // firstIndex 是索引个数（不是字节偏移）；GL 侧 glDrawElements 的 byte offset = firstQuad*6*4。
        vkCmdDrawIndexed(cmd, static_cast<u32>(command.quadCount * 6), 1,
                         static_cast<u32>(command.firstQuad * 6), 0, 0);
        ++m_Stats.drawCalls;
        m_Stats.quadCount += command.quadCount;
    }
}

void VKRenderer2D::FlushBatch() {
    m_Batch.End();
    // 跳帧（最小化等 BeginFrame 未开始的帧）期间没有命令缓冲可录：不写动态缓冲、
    // 不推进追加游标，否则游标会随跳帧帧数持续增长并白白扩容槽缓冲。
    if (!m_Batch.Commands().empty() && m_Device != nullptr && m_Device->InFrame()) {
        UploadVertices();
        DrawCommands();
    }
    m_Batch.Begin();
}

void VKRenderer2D::EndScene() {
    if (!m_Valid) {
        return;
    }
    if (!m_InScene) {
        return;
    }
    m_InScene = false;

    m_Batch.End();
    if (!m_Batch.Commands().empty() && m_Device != nullptr && m_Device->InFrame()) {
        UploadVertices();
        DrawCommands();
    }

    m_Batch.Clear();
    m_ViewProjection = glm::mat4(1.0f);
}

VkPipeline VKRenderer2D::GetOrCreatePipeline(VkRenderPass pass, VkFormat format) {
    // 交换链重建后默认 pass 是新的 VkRenderPass 句柄（旧 pass 已销毁、旧管线已无复用意义）。
    // 以交换链代数做粗粒度失效：代数一变就清空重建，缓存条目不会随反复 resize 累积。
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

    // 交换链重建 / FBO 反复重建会让旧 pass 的管线失效但仍在缓存里；
    // 条目很少（正常 1~2 条），超过上限时整体延迟销毁后重建，避免无限增长。
    constexpr std::size_t kMaxCachedPipelines = 8;
    if (m_Pipelines.size() >= kMaxCachedPipelines) {
        DestroyCachedPipelines();
    }

    const VkPipeline pipeline = CreatePipeline(pass, format);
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

VkPipeline VKRenderer2D::CreatePipeline(VkRenderPass pass, VkFormat format) {
    if (m_Context == nullptr || m_Device == nullptr || m_Shader == nullptr ||
        m_VertexArray == nullptr) {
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

    // 顶点输入：从 VKVertexArray 的属性列表生成（位置 Float2@0、UV Float2@8、颜色 UByte4@16）。
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    const std::vector<VKVertexAttribute>& vertexAttributes = m_VertexArray->Attributes();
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
    // 2D 精灵有翻转/旋转，不依赖绕序，关闭背面剔除（等价 GL 默认不剔除）。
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
    depthStencil.depthTestEnable = VK_FALSE;    // GLDevice::Init 关闭了深度测试
    depthStencil.depthWriteEnable = VK_FALSE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    depthStencil.stencilTestEnable = VK_FALSE;

    // 混合与 GLDevice::Init 的 glEnable(GL_BLEND) + glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA) 等价。
    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = VK_TRUE;
    blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
    blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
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
        GS_LOG_ERROR("Vulkan: 创建 2D 图形管线失败（格式 {}）: {} ({})", FormatName(format),
                     ResultName(result), static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

void VKRenderer2D::DestroyCachedPipelines() {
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

std::unique_ptr<IRenderer2D> CreateRenderer2D(VKContext& context, VKDevice& device,
                                              const ShaderSource& spriteShader) {
    auto renderer = std::make_unique<VKRenderer2D>(context, device, spriteShader);
    if (!renderer->IsValid()) {
        return nullptr;
    }
    return renderer;
}

} // namespace vk
} // namespace gs
