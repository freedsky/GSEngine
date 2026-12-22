#pragma once

#include <string>

#include "imgui.h"

namespace gs {
class ITexture;
struct EngineContext;
} // namespace gs

namespace gs::editor {

// ImGui 后端封装：ui 层唯一认识 imgui 后端的文件。
// 把「初始化顺序 / 每帧调用顺序 / 销毁顺序」三个最容易写错的点收口在这里。
//
// 生命周期约定（方案书 §2.3）：
//   Init 在 EditorLayer::OnAttach（GL 上下文已存在）；
//   Shutdown 必须在 EditorLayer::OnDetach 里调用（此时 GL 上下文仍存活，
//   Application::Shutdown 先清 Layer 再关后端），绝不能放析构函数。
class ImGuiBackend {
public:
    ImGuiBackend() = default;
    ~ImGuiBackend() = default;

    ImGuiBackend(const ImGuiBackend&) = delete;
    ImGuiBackend& operator=(const ImGuiBackend&) = delete;

    // 在当前 GL 上下文下初始化 ImGui 上下文 + SDL3 后端 + OpenGL3 后端 + 字体。
    // stateDir 非空（M4 项目模式：<项目>/.editor）时 imgui.ini 写到该目录；
    // 为空时保持旧行为写 exe 同目录。成功返回 true；失败写日志、逆序清理并保持可安全析构。
    [[nodiscard]] bool Init(gs::EngineContext& ctx, const std::string& stateDir = {});

    // 对称销毁：OpenGL3 → SDL3 → DestroyContext。可重复调用。
    void Shutdown();

    // 一帧：ImGui_ImplOpenGL3_NewFrame → ImGui_ImplSDL3_NewFrame → ImGui::NewFrame。
    // 未就绪时返回 false。
    [[nodiscard]] bool BeginFrame();

    // ImGui::Render + ImGui_ImplOpenGL3_RenderDrawData(GetDrawData())。
    void EndFrame();

    [[nodiscard]] bool IsReady() const noexcept { return m_Ready; }

    // 原始平台事件转发（注册给 IWindow::SetRawEventListener）。
    // 事件在 PollEvents 阶段进入 ImGui 队列，满足「事件先于 NewFrame」的硬性要求。
    static void OnRawEvent(void* user, const void* rawEvent);

    // 引擎纹理 → ImGui 纹理引用（GLuint ↔ ImTextureID 的转换只在这里出现）。
    [[nodiscard]] static ImTextureRef ToTexture(const gs::ITexture* texture);

    // 可执行文件所在目录（UTF-8，'/' 结尾不带分隔符）；取不到时返回 "."。
    // 无项目模式时 imgui.ini 与 editor.settings.json 写在这里（M4.4）；
    // 带 --project 时改为写 <项目>/.editor（见 ProjectMode.h）。
    [[nodiscard]] static std::string ExeDirectory();

private:
    // 加载中文字体；文件缺失/解析失败时回退 ImGui 默认字体并返回 false（不致命）。
    bool LoadFonts();

    bool m_ContextCreated = false;
    bool m_SdlBackendInited = false;
    bool m_GlBackendInited = false;
    bool m_Ready = false;

    // io.IniFilename 指向它的 c_str()：必须比 ImGui 上下文活得久（成员声明顺序保证）。
    std::string m_IniPath;
};

} // namespace gs::editor
