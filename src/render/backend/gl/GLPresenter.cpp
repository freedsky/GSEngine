#include "render/Presenter.h"

#include "render/backend/gl/GLInternal.h"

#include <glad/glad.h>

#include <memory>

#include "core/Log.h"
#include "render/Shader.h"
#include "render/Texture.h"

namespace gs {
namespace {

// 内建的"贴图"着色器：源码写死在这里，不走 assets。
// 理由：呈现是引擎基础设施，不该因为资源目录没配好就整窗黑屏；
// 而且这两段 GLSL 只有十几行，放进文件反而多一条可能出错的路径。
constexpr const char* kPresentVertexShader = R"(#version 330 core

out vec2 v_UV;

void main() {
    // 用 gl_VertexID 生成一个"盖住整个屏幕的大三角形"：
    //   id=0 → (0,0)   id=1 → (2,0)   id=2 → (0,2)
    // 映射到 NDC 就是 (-1,-1)、(3,-1)、(-1,3)，比四边形少一个顶点，
    // 也没有对角线接缝的问题。不需要 VBO —— 位置全由顶点序号算出来。
    vec2 pos = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_UV = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
)";

constexpr const char* kPresentFragmentShader = R"(#version 330 core

in vec2 v_UV;

uniform sampler2D u_Texture;

out vec4 FragColor;

void main() {
    // 强制 alpha = 1：窗口默认帧缓冲开着混合（GLDevice 初始化时设置），
    // 若把离屏纹理里残留的半透明 alpha 带过来，画面会被黑边"压暗"。
    FragColor = vec4(texture(u_Texture, v_UV).rgb, 1.0);
}
)";

class GLPresenter final : public IPresenter {
public:
    GLPresenter();
    ~GLPresenter() override;

    GLPresenter(const GLPresenter&) = delete;
    GLPresenter& operator=(const GLPresenter&) = delete;

    void Present(const ITexture& source, Extent2D windowSize) const override;

    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

private:
    std::unique_ptr<IShader> m_Shader;
    GLuint m_Vao = 0;   // 空 VAO：核心模式下即使不用顶点数组也必须绑定一个
    bool m_Valid = false;
};

GLPresenter::GLPresenter() {
    ShaderSource source;
    source.name = "present";
    source.vertex = kPresentVertexShader;
    source.fragment = kPresentFragmentShader;

    m_Shader = gl::CreateShader(source);
    if (!m_Shader) {
        GS_LOG_ERROR("Presenter: 呈现着色器编译失败");
        return;
    }

    glGenVertexArrays(1, &m_Vao);
    if (m_Vao == 0) {
        GS_LOG_ERROR("Presenter: glGenVertexArrays 失败");
        return;
    }

    m_Valid = true;
    GS_LOG_INFO("Presenter 已就绪（整数倍缩放 + letterbox）");
}

GLPresenter::~GLPresenter() {
    if (m_Vao != 0) {
        glDeleteVertexArrays(1, &m_Vao);
        m_Vao = 0;
    }
    m_Shader.reset();
}

void GLPresenter::Present(const ITexture& source, Extent2D windowSize) const {
    if (!m_Valid) {
        return;
    }
    if (!source.IsValid() || windowSize.IsEmpty()) {
        return;
    }

    // 防御性解绑：调用方应已解绑，但多一次绑定是零成本的，
    // 而"往自己正在采样的 FBO 里画"是未定义行为。
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    // 1) 整窗清黑 —— 这就是 letterbox 的"黑边"本身。
    glViewport(0, 0, windowSize.width, windowSize.height);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    // 2) 算出整数倍矩形，把视口设成它，再画三角形。
    const PresentRect rect =
        ComputePresentRect({source.Width(), source.Height()}, windowSize);
    if (rect.width <= 0 || rect.height <= 0) {
        return;
    }
    glViewport(rect.x, rect.y, rect.width, rect.height);

    m_Shader->Bind();
    m_Shader->SetInt("u_Texture", 0);
    source.Bind(0);

    glBindVertexArray(m_Vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);

    m_Shader->Unbind();
    // 视口保持在窗口尺寸：下一帧 BeginFrame 绑定 FBO 时会重新设置。
}

} // namespace

namespace gl {

std::unique_ptr<IPresenter> CreatePresenter() {
    auto presenter = std::make_unique<GLPresenter>();
    if (!presenter->IsValid()) {
        return nullptr;
    }
    return presenter;
}

} // namespace gl

} // namespace gs
