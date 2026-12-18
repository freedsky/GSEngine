#include "render/backend/gl/GLDevice.h"

#include "core/Log.h"
#include "platform/Window.h"
#include "render/backend/gl/GLInternal.h"

#include <glad/glad.h>

#include <memory>

namespace gs {
namespace {

// glad 需要的是 C 函数指针：void* (*)(const char*)。
// 而 IWindow::GetProcAddress 是虚成员函数，隐含 this，无法直接转换；
// 捕获了变量的 lambda 也不能转成函数指针。
// 解法：文件内静态指针 + 无捕获的自由函数。
// Init 只在主线程执行一次，因此这里不需要线程安全。
IWindow* g_LoaderWindow = nullptr;

void* LoadGLProcess(const char* name) {
    return g_LoaderWindow != nullptr ? g_LoaderWindow->GetProcAddress(name) : nullptr;
}

} // namespace

GLDevice::~GLDevice() {
    // Shutdown 可重复调用；这里兜底，避免忘记显式关闭。
    Shutdown();
}

bool GLDevice::Init(IWindow& window) {
    if (m_Initialized) {
        return true;
    }

    m_Window = &window;
    g_LoaderWindow = &window;

    // 返回 0 表示加载失败。失败后把状态清干净，IsValid 语义由调用方判断。
    if (gladLoadGLLoader(LoadGLProcess) == 0) {
        GS_LOG_ERROR("glad 加载 OpenGL 函数失败");
        m_Window = nullptr;
        g_LoaderWindow = nullptr;
        return false;
    }

    // gladLoadGLLoader 成功不代表版本够：GL 2.1 上下文也能加载，
    // 但 3.3 的函数指针会是空的。GLAD_GL_VERSION_3_3 是运行时标志。
    if (GLAD_GL_VERSION_3_3 == 0) {
        GS_LOG_ERROR("当前上下文不是 OpenGL 3.3 Core，引擎无法运行");
        m_Window = nullptr;
        g_LoaderWindow = nullptr;
        return false;
    }

    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    GS_LOG_INFO("OpenGL {} | {}", version != nullptr ? version : "unknown",
                 renderer != nullptr ? renderer : "unknown");

    // 2D 渲染约定（见 docs/CONVENTIONS.md 与 M2 设计）：
    // 1. 关闭深度测试 —— 层级由绘制顺序（画家算法）决定；
    // 2. 开启混合 —— 透明精灵、UI 面板、淡入淡出都依赖它。
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    // 纹理上传按 1 字节对齐，宽度不是 4 的倍数时也不会错位（M1 用）。
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    m_Initialized = true;
    SetViewport(window.Size());

    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        GS_LOG_WARN("Init 结束时存在 GL 错误: 0x{:04X}", static_cast<unsigned>(error));
    }

    return true;
}

void GLDevice::Shutdown() {
    if (!m_Initialized) {
        return;
    }

    // 不删除 GL 对象：上下文归 SDLWindow 所有，设备只是使用者。
    // 如果在这里 delete 纹理/缓冲，窗口析构后再次调用就会踩空。
    m_Initialized = false;
    m_Window = nullptr;
    g_LoaderWindow = nullptr;
}

void GLDevice::BeginFrame() {
    // M0 暂时无事可做。
    // M2 会在这里绑定 320×240 的离屏 FBO 并设置对应视口。
}

void GLDevice::EndFrame() {
    if (m_Window != nullptr) {
        m_Window->SwapBuffers();
    }
}

void GLDevice::SetClearColor(const Color& color) {
    m_ClearColor = color;
}

void GLDevice::Clear() {
    if (!m_Initialized) {
        return;
    }

    glClearColor(m_ClearColor.r, m_ClearColor.g, m_ClearColor.b, m_ClearColor.a);
    glClear(GL_COLOR_BUFFER_BIT);
}

void GLDevice::SetViewport(Extent2D size) {
    m_Viewport = size;
    if (m_Initialized) {
        glViewport(0, 0, size.width, size.height);
    }
}

void GLDevice::OnResize(Extent2D size) {
    SetViewport(size);
}

namespace gl {

std::unique_ptr<IDevice> CreateDevice() {
    return std::make_unique<GLDevice>();
}

} // namespace gl

} // namespace gs
