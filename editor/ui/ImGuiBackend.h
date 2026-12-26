#pragma once

#include <string>
#include <vector>

#include "imgui.h"

namespace gs {
class ITexture;
struct EngineContext;
} // namespace gs

namespace gs::editor {

// ImGui 后端封装：ui 层唯一认识 imgui 后端的文件。
// 把「初始化顺序 / 每帧调用顺序 / 销毁顺序」三个最容易写错的点收口在这里。
// 后端按 ActiveApi() 自动选择：OpenGL 走 imgui_impl_opengl3，Vulkan 走 imgui_impl_vulkan
// （经 IVulkanInterop 取原生句柄与默认 render pass）。
//
// 生命周期约定（方案书 §2.3）：
//   Init 在 EditorLayer::OnAttach（图形后端与默认 render pass 已存在）；
//   Shutdown 必须在 EditorLayer::OnDetach 里调用（此时图形后端仍存活，
//   Application::Shutdown 先清 Layer 再关后端），绝不能放析构函数。
class ImGuiBackend {
public:
    ImGuiBackend() = default;
    ~ImGuiBackend() = default;

    ImGuiBackend(const ImGuiBackend&) = delete;
    ImGuiBackend& operator=(const ImGuiBackend&) = delete;

    // 在当前图形后端下初始化 ImGui 上下文 + SDL3 后端 + 渲染后端（GL3 / Vulkan）+ 字体。
    // stateDir 非空（M4 项目模式：<项目>/.editor）时 imgui.ini 写到该目录；
    // 为空时保持旧行为写 exe 同目录。成功返回 true；失败写日志、逆序清理并保持可安全析构。
    [[nodiscard]] bool Init(gs::EngineContext& ctx, const std::string& stateDir = {});

    // 对称销毁：Vulkan/OpenGL3 → SDL3 → DestroyContext。可重复调用。
    void Shutdown();

    // 一帧：渲染后端 NewFrame（Vulkan 先检测交换链重建并重建主管线）→ SDL3 NewFrame → ImGui NewFrame。
    // 未就绪时返回 false。
    [[nodiscard]] bool BeginFrame();

    // ImGui::Render + 渲染后端 RenderDrawData（GL3 立即绘制；Vulkan 录进当前帧命令缓冲）。
    void EndFrame();

    [[nodiscard]] bool IsReady() const noexcept { return m_Ready; }

    // 原始平台事件转发（注册给 IWindow::SetRawEventListener）。
    // 事件在 PollEvents 阶段进入 ImGui 队列，满足「事件先于 NewFrame」的硬性要求。
    static void OnRawEvent(void* user, const void* rawEvent);

    // 引擎纹理 → ImGui 纹理引用（GLuint ↔ ImTextureID；Vulkan 为 VkImageView 注册的
    // 描述符集，按 ITexture* 缓存并在 view 变化时重建，Shutdown 时清空）。
    [[nodiscard]] static ImTextureRef ToTexture(const gs::ITexture* texture);

    // 可执行文件所在目录（UTF-8，'/' 结尾不带分隔符）；取不到时返回 "."。
    // 无项目模式时 imgui.ini 与 editor.settings.json 写在这里（M4.4）；
    // 带 --project 时改为写 <项目>/.editor（见 ProjectMode.h）。
    [[nodiscard]] static std::string ExeDirectory();

private:
    // 加载中文字体；文件缺失/解析失败时回退 ImGui 默认字体并返回 false（不致命）。
    bool LoadFonts();

    // 字体文件字节：走 FileSystem 按 UTF-8→宽字符读入再交 AddFontFromMemoryTTF，
    // 避开 AddFontFromFileTTF 的窄字符 fopen 打不开非 ASCII 路径（中文项目目录等）的问题。
    // ImGui 1.92+ 要求字体数据在 atlas 生命周期内持续有效（FontDataOwnedByAtlas=false）。
    std::vector<unsigned char> m_FontData;

    // Vulkan：交换链重建（窗口改尺寸等）后默认 render pass 换新，按新 pass 重建 ImGui 主管线。
    void RefreshVulkanSwapchainDependentState();

    bool m_ContextCreated = false;
    bool m_SdlBackendInited = false;
    bool m_GlBackendInited = false;
    bool m_VkBackendInited = false;
    bool m_UseVulkan = false;
    bool m_Ready = false;

    // Vulkan 交换链相关缓存：Init 记录，交换链重建时据此判断是否需要重建 ImGui 主管线。
    void* m_VkRenderPass = nullptr;
    unsigned long long m_VkSwapchainGeneration = 0;
    unsigned m_VkMinImageCount = 0;

    // io.IniFilename 指向它的 c_str()：必须比 ImGui 上下文活得久（成员声明顺序保证）。
    std::string m_IniPath;
};

} // namespace gs::editor
