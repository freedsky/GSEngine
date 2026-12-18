#include "render/Renderer2D.h"

#include "render/backend/gl/GLInternal.h"

#include <glad/glad.h>

#include <cstddef>
#include <memory>

#include "assets/Image.h"
#include "core/Log.h"
#include "render/Buffer.h"
#include "render/Camera2D.h"
#include "render/Shader.h"
#include "render/SpriteBatch.h"
#include "render/Texture.h"

namespace gs {
namespace {

// 属性 location 必须与 sprite.vert 里的 layout(location = N) 一致。
// 三个数字写在这里而不是散落在调用点，改一处就能对齐。
constexpr u32 kPositionLocation = 0;
constexpr u32 kUvLocation = 1;
constexpr u32 kColorLocation = 2;

// 纯色四边形用的 1×1 白纹理。
// 过滤必须 Nearest、环绕必须 ClampToEdge：
//   - Linear 下采样 1×1 会取到"邻近像素"，等这张纹理换成带 alpha 的遮罩就会露馅；
//   - Repeat 对 1×1 恰好等价于 Clamp，问题会潜伏到换成 2×2 或图集时才爆发。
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

// 持续性错误的告警只打一次：这些条件每帧都可能成立，330fps 下会把日志冲爆。
bool g_LoggedNotInScene = false;
bool g_LoggedSubmitFail = false;

class GLRenderer2D final : public IRenderer2D {
public:
    explicit GLRenderer2D(const ShaderSource& spriteShader);
    ~GLRenderer2D() override;

    GLRenderer2D(const GLRenderer2D&) = delete;
    GLRenderer2D& operator=(const GLRenderer2D&) = delete;

    void BeginScene(const Camera2D& camera) override;
    void DrawSprite(const Sprite& sprite) override;
    void DrawQuad(const glm::vec2& center, const glm::vec2& size,
                  const glm::vec4& color, u8 layer, u16 order) override;
    u16 AllocateOrderRange(u16 count) override;
    void EndScene() override;

    [[nodiscard]] const Renderer2DStats& Stats() const noexcept override {
        return m_Stats;
    }
    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

private:
    // 提交一个精灵；批次满时先冲一次再重试。
    void SubmitOrFlush(const Sprite& sprite);

    // 排序 + 上传 + 绘制，然后重新 Begin，使调用方可以继续提交。
    void FlushBatch();

    void UploadVertices();
    void DrawCommands();

    std::unique_ptr<IShader> m_Shader;
    std::shared_ptr<ITexture> m_WhiteTexture;

    std::shared_ptr<IVertexBuffer> m_VertexBuffer;
    std::shared_ptr<IIndexBuffer> m_IndexBuffer;
    std::shared_ptr<IVertexArray> m_VertexArray;

    SpriteBatch m_Batch;

    glm::mat4 m_ViewProjection{1.0f};
    Renderer2DStats m_Stats;
    // 下一个可用的 order（本场景内）。BeginScene 归零。
    // 提交精灵时也会推进它，所以 AllocateOrderRange 分到的区间永远排在
    // "已经提交过的所有元素"之后——文字不会莫名其妙被压在先前画的精灵下面。
    // 用 u32 累加，避免在夹紧判断里先溢出。
    u32 m_NextOrder = 0;
    bool m_Valid = false;
    bool m_InScene = false;
};

GLRenderer2D::GLRenderer2D(const ShaderSource& spriteShader) {
    m_Shader = gl::CreateShader(spriteShader);
    if (!m_Shader) {
        GS_LOG_ERROR("Renderer2D: 精灵着色器创建失败");
        return;
    }

    m_WhiteTexture = CreateWhiteTexture();
    if (!m_WhiteTexture) {
        GS_LOG_ERROR("Renderer2D: 1x1 白纹理创建失败");
        return;
    }

    m_VertexArray = gl::CreateVertexArray();
    m_VertexBuffer = gl::CreateVertexBuffer(BufferUsage::Dynamic);   // 每帧重传
    m_IndexBuffer = gl::CreateIndexBuffer(BufferUsage::Static);      // 一次生成、永不修改

    if (!m_VertexArray || !m_VertexBuffer || !m_IndexBuffer) {
        GS_LOG_ERROR("Renderer2D: 缓冲创建失败");
        return;
    }

    // 顺序有讲究：先把两个缓冲挂到 VAO 上，再描述属性——
    // glVertexAttribPointer 会把"当前绑定的 VBO"记录进"当前绑定的 VAO"。
    m_VertexArray->SetVertexBuffer(m_VertexBuffer);
    m_VertexArray->SetIndexBuffer(m_IndexBuffer);

    const u32 stride = static_cast<u32>(sizeof(SpriteVertex));
    m_VertexArray->AddAttribute(kPositionLocation, ShaderDataType::Float2, false,
                                stride, offsetof(SpriteVertex, position));
    m_VertexArray->AddAttribute(kUvLocation, ShaderDataType::Float2, false, stride,
                                offsetof(SpriteVertex, uv));
    // 颜色是 u8vec4，必须归一化：否则着色器拿到的是 0..255 而不是 0..1。
    m_VertexArray->AddAttribute(kColorLocation, ShaderDataType::UByte4, true, stride,
                                offsetof(SpriteVertex, color));

    // 索引与精灵内容无关，整份上传一次；之后每次 draw call 只换偏移。
    m_IndexBuffer->SetData(m_Batch.Indices().data(), m_Batch.Indices().size());

    m_Shader->Bind();
    m_Shader->SetInt("u_Texture", 0);   // 纹理单元 0，与 DrawCommands 里的 Bind(0) 对应
    m_Shader->Unbind();

    m_Valid = true;
    GS_LOG_INFO("Renderer2D 已就绪 | 单批上限 {} 四边形 | 顶点 {} 字节",
                 SpriteBatch::kMaxQuads, sizeof(SpriteVertex));
}

GLRenderer2D::~GLRenderer2D() {
    // GL 对象由各包装类的析构负责删除；这里只要保证顺序是"先容器后内容"。
    // Application 会先清空 Layer 栈（从而析构 Renderer2D），再销毁 GL 上下文。
    m_VertexArray.reset();
    m_IndexBuffer.reset();
    m_VertexBuffer.reset();
    m_WhiteTexture.reset();
    m_Shader.reset();
}

void GLRenderer2D::BeginScene(const Camera2D& camera) {
    if (!m_Valid) {
        return;
    }

    m_ViewProjection = camera.GetViewProjection();
    m_Batch.Begin();
    m_Stats = {};
    // order 只在"一次场景"内需要互不相同：新场景重新从 0 开始分配，
    // 否则连续跑几百帧后游标会顶到 0xFFFF 上限。
    m_NextOrder = 0;
    m_InScene = true;
}

void GLRenderer2D::SubmitOrFlush(const Sprite& sprite) {
    // 显式给了 order 的元素也算"这个 order 用过了"：后续 AllocateOrderRange
    // 分配的区间会排在它之后，于是"后提交的元素画在上面"这条直觉不会被打断。
    const u32 used = static_cast<u32>(sprite.order) + 1u;
    if (used > m_NextOrder) {
        m_NextOrder = used;
    }

    // 先判断是否已满再提交：SpriteBatch::Submit 在满时会记错误日志并返回 false，
    // 而渲染器本就能通过冲批恢复——正常的"超单批自动冲批"路径不该报错。
    if (m_Batch.Count() < SpriteBatch::kMaxQuads && m_Batch.Submit(sprite)) {
        return;
    }

    // 批次已满：先冲掉，再重试一次。
    // 注意这会打断排序的全局性——分段边界之后的低位 layer 精灵会画在之前的内容之上。
    // 16384 的上限让 1 万精灵不会触发这条路径；真触发了说明该分帧或分场景。
    FlushBatch();

    if (!m_Batch.Submit(sprite)) {
        if (!g_LoggedSubmitFail) {
            GS_LOG_ERROR("Renderer2D: 冲批后仍无法提交，精灵被丢弃");
            g_LoggedSubmitFail = true;
        }
    }
}

void GLRenderer2D::DrawSprite(const Sprite& sprite) {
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
    // 尺寸非正会生成退化三角形：不报错，但要占 4 个顶点，直接跳过更划算。
    if (!(sprite.size.x > 0.0f) || !(sprite.size.y > 0.0f)) {
        return;
    }

    Sprite resolved = sprite;
    if (resolved.texture == nullptr) {
        resolved.texture = m_WhiteTexture.get();   // 无纹理 = 纯色方块
    }
    SubmitOrFlush(resolved);
}

void GLRenderer2D::DrawQuad(const glm::vec2& center, const glm::vec2& size,
                            const glm::vec4& color, u8 layer, u16 order) {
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

u16 GLRenderer2D::AllocateOrderRange(u16 count) {
    constexpr u32 kLimit = 0xFFFFu;

    if (m_NextOrder >= kLimit) {
        // 一个场景用光了 65535 个 order。真到这一步说明有人把成千上万个独立
        // 元素都塞进同一层，排序已经没有意义了。夹在末尾，别再越界。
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

void GLRenderer2D::UploadVertices() {
    const std::vector<SpriteVertex>& vertices = m_Batch.Vertices();
    if (vertices.empty()) {
        return;
    }
    // SetData 会重建存储（glBufferData），等于丢弃旧内容。
    // 对每帧全量上传的场景，这比 glBufferSubData 更不容易触发驱动同步等待。
    m_VertexBuffer->SetData(vertices.data(), vertices.size() * sizeof(SpriteVertex));
}

void GLRenderer2D::DrawCommands() {
    m_Shader->Bind();
    m_Shader->SetMat4("u_ViewProjection", m_ViewProjection);
    m_Shader->SetInt("u_Texture", 0);

    m_VertexArray->Bind();

    // 相同纹理不重复绑定：命令已经按纹理排好序，这里只需要跳过连续重复项。
    const ITexture* boundTexture = nullptr;
    for (const SpriteDrawCommand& cmd : m_Batch.Commands()) {
        if (cmd.texture != boundTexture) {
            cmd.texture->Bind(0);
            boundTexture = cmd.texture;
            ++m_Stats.textureBinds;
        }

        // 共享索引缓冲：第 firstQuad 个四边形的索引起点是 firstQuad * 6 个索引。
        const std::size_t indexOffset = cmd.firstQuad * 6 * sizeof(u32);
        glDrawElements(GL_TRIANGLES,
                       static_cast<GLsizei>(cmd.quadCount * 6),
                       GL_UNSIGNED_INT,
                       reinterpret_cast<const void*>(indexOffset));

        ++m_Stats.drawCalls;
        m_Stats.quadCount += cmd.quadCount;
    }

    m_VertexArray->Unbind();
    m_Shader->Unbind();
}

void GLRenderer2D::FlushBatch() {
    m_Batch.End();   // 幂等：重复调用不会重复排序
    if (!m_Batch.Commands().empty()) {
        UploadVertices();
        DrawCommands();
    }
    // 重新开始收集，调用方可以继续 Submit。
    m_Batch.Begin();
}

void GLRenderer2D::EndScene() {
    if (!m_Valid) {
        return;
    }
    if (!m_InScene) {
        return;
    }
    m_InScene = false;

    m_Batch.End();
    if (!m_Batch.Commands().empty()) {
        UploadVertices();
        DrawCommands();
    }

    m_Batch.Clear();
    m_ViewProjection = glm::mat4(1.0f);
}

} // namespace

namespace gl {

std::unique_ptr<IRenderer2D> CreateRenderer2D(const ShaderSource& spriteShader) {
    auto renderer = std::make_unique<GLRenderer2D>(spriteShader);
    if (!renderer->IsValid()) {
        return nullptr;
    }
    return renderer;
}

} // namespace gl

} // namespace gs
