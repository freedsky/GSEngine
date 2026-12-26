#include "manager/ui/ImGuiBackend.h"

#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_sdl3.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
// <Windows.h> 把 CreateWindow 定义成宏（CreateWindowA/W），会撞上平台层的 gs::CreateWindow。
#ifdef CreateWindow
#undef CreateWindow
#endif
#endif

#include "app/EngineContext.h"
#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "platform/FileSystem.h"
#include "platform/Window.h"
#include "render/Texture.h"

namespace gs::manager {
namespace {

constexpr const char* kFontRelativePath = "fonts/NotoSansSC-Regular.otf";
constexpr float kFontPixelSize = 16.0f;
constexpr const char* kGlslVersion = "#version 330 core";

// 基本合法性检查：imgui.ini 应是纯文本、由 "[Section]" 与 "Key=Value" 行组成。
// 损坏（二进制垃圾、截断成别的格式、超大）→ 删除文件，让 ImGui 以全新状态启动，
// EditorLayout 发现没有 Dock 节点后会重建 M1 默认布局（M4.5）。
bool IsIniPlausible(const std::string& text) {
    if (text.empty() || text.size() > 4u * 1024u * 1024u) {
        return false;
    }
    bool hasSection = false;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('\n', start);
        std::string_view line(text);
        line = line.substr(start, (end == std::string::npos ? text.size() : end) - start);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (!line.empty()) {
            for (const char c : line) {
                const unsigned char u = static_cast<unsigned char>(c);
                if (u < 0x09 || (u > 0x0D && u < 0x20)) {
                    return false; // 控制字符/二进制垃圾
                }
            }
            if (line.front() == '[') {
                if (line.back() != ']') {
                    return false;
                }
                hasSection = true;
            } else if (line.front() == ';' || line.front() == '#') {
                // 注释：忽略
            } else if (line.find('=') == std::string_view::npos) {
                return false;
            }
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return hasSection;
}

void SanitizeIniFile(const std::string& path) {
    // 首次运行没有 imgui.ini 是正常情况：先 Exists 再读，避免 ReadBinary 对
    // "文件不存在"打 ERROR 误导用户（M4.5）。
    if (!gs::FileSystem::Exists(path)) {
        return;
    }
    const auto bytes = gs::FileSystem::ReadBinary(path);
    if (!bytes) {
        return; // 存在但不可读：交给 ImGui 以全新状态启动
    }
    const std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    if (!IsIniPlausible(text)) {
        // 走 FileSystem::RemoveFile（UTF-8 → 宽字符）：exe 放在中文路径下 std::filesystem 直接
        // 拿 UTF-8 窄串会按系统代码页解码而失败。
        if (gs::FileSystem::RemoveFile(path)) {
            GS_LOG_WARN("manager.imgui.ini 损坏或格式异常，已删除并重建默认布局: {}", path);
        } else {
            // 删不掉也继续启动：DockBuilderGetNode 为空仍会重建默认布局，ImGui 退出时会覆盖写。
            GS_LOG_WARN("manager.imgui.ini 损坏或格式异常且无法删除（仍将重建默认布局）: {}", path);
        }
    }
}

// 管理器自己的布局文件：与编辑器同目录（x64/<Config>/）但分开命名，避免覆盖编辑器停靠布局。
std::string ResolveIniPath() {
    return ImGuiBackend::ExeDirectory() + "/manager.imgui.ini";
}

} // namespace

std::string ImGuiBackend::ExeDirectory() {
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD capacity = static_cast<DWORD>(MAX_PATH * 4);
    const DWORD length = GetModuleFileNameW(nullptr, buffer, capacity);
    if (length > 0 && length < capacity) {
        const std::filesystem::path exePath{buffer};
        const std::wstring dir = exePath.parent_path().wstring();
        const int utf8Length =
            WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (utf8Length > 1) {
            std::string utf8(static_cast<std::size_t>(utf8Length), '\0');
            WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, utf8.data(), utf8Length, nullptr,
                                nullptr);
            utf8.resize(static_cast<std::size_t>(utf8Length - 1));
            return utf8;
        }
    }
#endif
    return ".";
}

bool ImGuiBackend::Init(gs::EngineContext& ctx, const std::string& fontPath) {
    if (m_Ready) {
        return true;
    }

    // 先校验/清理 ini，再创建上下文：ImGui 首次 NewFrame 时会读它。
    m_IniPath = ResolveIniPath();
    SanitizeIniFile(m_IniPath);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    m_ContextCreated = true;

    ImGuiIO& io = ImGui::GetIO();
    // 停靠开启；多视口（ViewportsEnable）在基础版明确保持关闭（方案书 §11 风险 26）。
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    io.IniFilename = m_IniPath.c_str();

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 3.0f;
    style.FrameRounding = 3.0f;
    style.PopupRounding = 3.0f;
    style.ScrollbarRounding = 3.0f;
    style.GrabRounding = 3.0f;

    LoadFonts(fontPath);

    // 无头（如非 GL 窗口）时 NativeHandle / GLContextHandle 为空：报错并清理。
    SDL_Window* window = static_cast<SDL_Window*>(ctx.window.NativeHandle());
    void* glContext = ctx.window.GLContextHandle();
    if (window == nullptr || glContext == nullptr) {
        GS_LOG_ERROR("管理器: ImGui 初始化失败: 窗口句柄或 GL 上下文为空（管理器仅支持 OpenGL 窗口）");
        Shutdown();
        return false;
    }

    if (!ImGui_ImplSDL3_InitForOpenGL(window, glContext)) {
        GS_LOG_ERROR("ImGui 初始化失败: ImGui_ImplSDL3_InitForOpenGL 返回 false");
        Shutdown();
        return false;
    }
    m_SdlBackendInited = true;

    if (!ImGui_ImplOpenGL3_Init(kGlslVersion)) {
        GS_LOG_ERROR("ImGui 初始化失败: ImGui_ImplOpenGL3_Init 返回 false");
        Shutdown();
        return false;
    }
    m_GlBackendInited = true;

    m_Ready = true;
    GS_LOG_INFO("管理器 ImGui 后端已就绪（docking 开启、多视口关闭、布局文件 {}）", m_IniPath);
    return true;
}

void ImGuiBackend::Shutdown() {
    // 逆序：渲染后端 → 平台后端 → 上下文。可重复调用（每一步按标志位守卫）。
    if (m_GlBackendInited) {
        ImGui_ImplOpenGL3_Shutdown();
        m_GlBackendInited = false;
    }
    if (m_SdlBackendInited) {
        ImGui_ImplSDL3_Shutdown();
        m_SdlBackendInited = false;
    }
    if (m_ContextCreated) {
        ImGui::DestroyContext();
        m_ContextCreated = false;
    }
    m_FontData.clear();
    m_FontData.shrink_to_fit();
    m_Ready = false;
}

bool ImGuiBackend::BeginFrame() {
    if (!m_Ready) {
        return false;
    }
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    return true;
}

void ImGuiBackend::EndFrame() {
    if (!m_Ready) {
        return;
    }
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

void ImGuiBackend::OnRawEvent(void* user, const void* rawEvent) {
    (void)user;
    if (rawEvent != nullptr) {
        ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(rawEvent));
    }
}

ImTextureRef ImGuiBackend::ToTexture(const gs::ITexture* texture) {
    const u64 nativeId = (texture != nullptr) ? texture->NativeId() : 0;
    return ImTextureRef(static_cast<ImTextureID>(nativeId));
}

bool ImGuiBackend::LoadFonts(const std::string& fontPathArg) {
    ImGuiIO& io = ImGui::GetIO();
    std::string fontPath = fontPathArg.empty() ? AssetPaths::PathOf(kFontRelativePath) : fontPathArg;

    // 用 FileSystem::Exists 而非 std::filesystem::exists：前者把 UTF-8 路径转宽字符，
    // exe/assets 位于中文路径下也能找到字体（后者按系统代码页解码 UTF-8 窄串会找不到）。
    const bool exists = !fontPath.empty() && gs::FileSystem::Exists(fontPath);
    if (exists) {
        // 不能直接 AddFontFromFileTTF：它在 Windows 内部用窄字符 fopen(filename, "rb")，
        // UTF-8 路径只要含非 ASCII 字符就按系统代码页解码失败并触发断言。
        // 先用 FileSystem::ReadBinary（UTF-8→宽字符）读入字节，再走 AddFontFromMemoryTTF；
        // 数据由 m_FontData 持有，设置 FontDataOwnedByAtlas=false 避免 ImGui 释放非它分配的内存。
        std::optional<std::vector<gs::u8>> bytes = gs::FileSystem::ReadBinary(fontPath);
        if (bytes && bytes->size() > 100) {
            m_FontData = std::move(*bytes);
            ImFontConfig config;
            config.FontDataOwnedByAtlas = false;
            if (ImFont* font = io.Fonts->AddFontFromMemoryTTF(
                    m_FontData.data(), static_cast<int>(m_FontData.size()), kFontPixelSize, &config,
                    io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
                font != nullptr) {
                GS_LOG_INFO("管理器字体已加载: {}", fontPath);
                return true;
            }
            GS_LOG_ERROR("管理器字体解析失败: {}（回退 ImGui 默认字体）", fontPath);
        } else {
            GS_LOG_ERROR("管理器字体读取失败: {}（回退 ImGui 默认字体）", fontPath);
        }
    }

    io.Fonts->AddFontDefault();
    GS_LOG_WARN("管理器中文字体不可用: {}（回退 ImGui 默认字体，界面中文可能显示为问号）",
                fontPath.empty() ? "未指定字体路径" : fontPath);
    return false;
}

} // namespace gs::manager
