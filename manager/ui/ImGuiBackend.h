#pragma once

#include <string>
#include <vector>

#include "imgui.h"

namespace gs {
class ITexture;
struct EngineContext;
} // namespace gs

namespace gs::manager {

// ImGui 后端封装：ui 层唯一认识 imgui 后端的文件。
// 把「初始化顺序 / 每帧调用顺序 / 销毁顺序」三个最容易写错的点收口在这里。
//
// 复制自 editor/ui/ImGuiBackend（方案书 §6.3：先复制不共享）；
// 生命周期约定：Init 在 ManagerLayer::OnAttach（GL 上下文已存在）；
// Shutdown 必须在 ManagerLayer::OnDetach 里调用（此时 GL 上下文仍存活）。
class ImGuiBackend {
public:
    ImGuiBackend() = default;
    ~ImGuiBackend() = default;

    ImGuiBackend(const ImGuiBackend&) = delete;
    ImGuiBackend& operator=(const ImGuiBackend&) = delete;

    // 在当前 GL 上下文下初始化 ImGui 上下文 + SDL3 后端 + OpenGL3 后端 + 字体。
    // fontPath 为空时回退 AssetPaths 的 fonts/NotoSansSC-Regular.otf。
    // 成功返回 true；失败写日志、逆序清理并保持可安全析构。
    [[nodiscard]] bool Init(gs::EngineContext& ctx, const std::string& fontPath = {});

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

    // 可执行文件所在目录（UTF-8，'/' 分隔，不带末尾 '/'）；取不到时返回 "."。
    // 管理器状态（manager.imgui.ini / manager.settings.json / recent_projects.json）写在这里；
    // 与编辑器的 editor.settings.json / imgui.ini 同目录但不共用文件名。
    [[nodiscard]] static std::string ExeDirectory();

private:
    // 加载中文字体；文件缺失/解析失败时回退 ImGui 默认字体并返回 false（不致命）。
    bool LoadFonts(const std::string& fontPath);

    // 字体文件字节：走 FileSystem 按 UTF-8→宽字符读入再交 AddFontFromMemoryTTF，
    // 避开 AddFontFromFileTTF 的窄字符 fopen 打不开非 ASCII 路径（引擎/项目位于中文目录等）的问题。
    std::vector<unsigned char> m_FontData;

    bool m_ContextCreated = false;
    bool m_SdlBackendInited = false;
    bool m_GlBackendInited = false;
    bool m_Ready = false;

    // io.IniFilename 指向它的 c_str()：必须比 ImGui 上下文活得久（成员声明顺序保证）。
    std::string m_IniPath;
};

} // namespace gs::manager
