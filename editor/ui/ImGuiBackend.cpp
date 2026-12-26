#include "editor/ui/ImGuiBackend.h"

#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_sdl3.h"
#ifndef IMGUI_IMPL_VULKAN_USE_VOLK
#define IMGUI_IMPL_VULKAN_USE_VOLK
#endif
#include "backends/imgui_impl_vulkan.h"

#include "render/GraphicsBackend.h"
#include "render/backend/vk/IVulkanInterop.h"

#include <filesystem>
#include <unordered_map>
#include <unordered_set>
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

namespace gs::editor {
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
            GS_LOG_WARN("imgui.ini 损坏或格式异常，已删除并重建默认布局: {}", path);
        } else {
            // 删不掉也继续启动：DockBuilderGetNode 为空仍会重建默认布局，ImGui 退出时会覆盖写。
            GS_LOG_WARN("imgui.ini 损坏或格式异常且无法删除（仍将重建默认布局）: {}", path);
        }
    }
}

// imgui.ini 默认放 exe 同目录：避免"VS 里跑（cwd=工程根）"与"双击 exe（cwd=exe 目录）"
// 两种启动方式读写到不同的布局文件（方案书 M1.3）。
// stateDir 非空（M4 项目模式）时写到 <项目>/.editor，两个项目的布局互不串目录。
std::string ResolveIniPath(const std::string& stateDir) {
    const std::string dir = stateDir.empty() ? ImGuiBackend::ExeDirectory() : stateDir;
    return dir + "/imgui.ini";
}

// ---- Vulkan 纹理预览缓存 ----
// ImTextureID → 由 ImGui_ImplVulkan_AddTexture 分配的描述符集（占用 DescriptorPool 容量）。
// 按 ITexture* 缓存，并在每次查询时比对当前 imageView 是否仍是同一视图：
//   - FBO Resize 后颜色附件 view 换新 → view 不一致 → 归还旧描述符并重新注册；
//   - 旧纹理销毁、地址被复用给新纹理 → 新 view 仍是当前句柄（地址即句柄值），描述符照常可用；
//   - 地址复用但 view 不同 → 同样走重建分支。
// 必须随 ImGui 后端生命周期清理（Shutdown 时归还全部描述符，避免悬挂引用与容量泄漏）。
struct VkPreviewEntry {
    const void* view = nullptr;
    ImTextureID textureId = 0;
};

std::unordered_map<const gs::ITexture*, VkPreviewEntry> g_VkPreviewCache;
std::unordered_set<const gs::ITexture*> g_VkPreviewWarned;

void ResetVkPreviewCache(bool releaseDescriptors) {
    if (releaseDescriptors) {
        for (const auto& [texture, entry] : g_VkPreviewCache) {
            if (entry.textureId != 0) {
                ImGui_ImplVulkan_RemoveTexture(
                    reinterpret_cast<VkDescriptorSet>(static_cast<uintptr_t>(entry.textureId)));
            }
        }
    }
    g_VkPreviewCache.clear();
    g_VkPreviewWarned.clear();
}

void WarnPreviewUnavailableOnce(const gs::ITexture* texture, const char* reason) {
    if (!g_VkPreviewWarned.insert(texture).second) {
        return;
    }
    GS_LOG_WARN("ImGui Vulkan: 纹理预览不可用（{}），本次按无纹理绘制；同一纹理会继续静默回退",
                reason);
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

bool ImGuiBackend::Init(gs::EngineContext& ctx, const std::string& stateDir) {
    if (m_Ready) {
        return true;
    }

    // 先校验/清理 ini，再创建上下文：ImGui 首次 NewFrame 时会读它。
    m_IniPath = ResolveIniPath(stateDir);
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

    LoadFonts();

    SDL_Window* window = static_cast<SDL_Window*>(ctx.window.NativeHandle());
    if (window == nullptr) {
        GS_LOG_ERROR("ImGui 初始化失败: 窗口句柄为空");
        Shutdown();
        return false;
    }

    m_UseVulkan = (ctx.api == gs::GraphicsApi::Vulkan);
    if (m_UseVulkan) {
        auto* interop = dynamic_cast<gs::IVulkanInterop*>(gs::ActiveBackend());
        gs::IVulkanInterop::InitInfo ni{};
        if (interop == nullptr || !interop->QueryInitInfo(ni) || ni.defaultRenderPass == nullptr) {
            GS_LOG_ERROR("ImGui 初始化失败: Vulkan 互操作信息不可用（ActiveBackend 非 VK 或默认 pass 未就绪）");
            Shutdown();
            return false;
        }
        if (!ImGui_ImplSDL3_InitForVulkan(window)) {
            GS_LOG_ERROR("ImGui 初始化失败: ImGui_ImplSDL3_InitForVulkan 返回 false");
            Shutdown();
            return false;
        }
        m_SdlBackendInited = true;

        ImGui_ImplVulkan_InitInfo info{};
        info.ApiVersion = VK_API_VERSION_1_1;
        info.Instance = static_cast<VkInstance>(ni.instance);
        info.PhysicalDevice = static_cast<VkPhysicalDevice>(ni.physicalDevice);
        info.Device = static_cast<VkDevice>(ni.device);
        info.QueueFamily = ni.graphicsQueueFamily;
        info.Queue = static_cast<VkQueue>(ni.graphicsQueue);
        info.DescriptorPool = VK_NULL_HANDLE;
        info.DescriptorPoolSize = 160;
        info.MinImageCount = ni.minImageCount >= 2 ? ni.minImageCount : 2;
        info.ImageCount = ni.imageCount >= info.MinImageCount ? ni.imageCount : info.MinImageCount;
        info.PipelineInfoMain.RenderPass = static_cast<VkRenderPass>(ni.defaultRenderPass);
        info.PipelineInfoMain.Subpass = 0;
        info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        if (!ImGui_ImplVulkan_Init(&info)) {
            GS_LOG_ERROR("ImGui 初始化失败: ImGui_ImplVulkan_Init 返回 false");
            Shutdown();
            return false;
        }
        m_VkBackendInited = true;
        m_VkRenderPass = ni.defaultRenderPass;
        m_VkSwapchainGeneration = interop->SwapchainGeneration();
        m_VkMinImageCount = info.MinImageCount;
        ResetVkPreviewCache(false);
        m_Ready = true;
        GS_LOG_INFO("ImGui 后端已就绪（Vulkan、docking 开启、多视口关闭、布局文件 {}）", m_IniPath);
        return true;
    }

    // OpenGL 分支（保持原行为）
    void* glContext = ctx.window.GLContextHandle();
    if (glContext == nullptr) {
        GS_LOG_ERROR("ImGui 初始化失败: GL 上下文为空（OpenGL 后端）");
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
    GS_LOG_INFO("ImGui 后端已就绪（docking 开启、多视口关闭、布局文件 {}）", m_IniPath);
    return true;
}

void ImGuiBackend::Shutdown() {
    // 逆序：渲染后端 → 平台后端 → 上下文。可重复调用（每一步按标志位守卫）。
    if (m_VkBackendInited) {
        // 先等 GPU 空闲：ImGui 自持的管线/缓冲/描述符池与预览缓存里的纹理描述符可能仍被
        // 上一帧命令缓冲引用，直接销毁会触发校验错误（VUID-vkFreeDescriptorSets-00309 等）。
        if (auto* interop = dynamic_cast<gs::IVulkanInterop*>(gs::ActiveBackend());
            interop != nullptr) {
            if (!interop->WaitIdle()) {
                GS_LOG_WARN("ImGui Vulkan 关闭: vkDeviceWaitIdle 未成功，继续释放（可能报校验告警）");
            }
        }
        ResetVkPreviewCache(true);
        ImGui_ImplVulkan_Shutdown();
        m_VkBackendInited = false;
        m_VkRenderPass = nullptr;
        m_VkSwapchainGeneration = 0;
        m_VkMinImageCount = 0;
    }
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
    m_UseVulkan = false;
}

bool ImGuiBackend::BeginFrame() {
    if (!m_Ready) {
        return false;
    }
    if (m_UseVulkan) {
        RefreshVulkanSwapchainDependentState();
        ImGui_ImplVulkan_NewFrame();
    } else {
        ImGui_ImplOpenGL3_NewFrame();
    }
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    return true;
}

void ImGuiBackend::EndFrame() {
    if (!m_Ready) {
        return;
    }
    ImGui::Render();
    if (m_UseVulkan) {
        auto* interop = dynamic_cast<gs::IVulkanInterop*>(gs::ActiveBackend());
        if (interop != nullptr) {
            void* commandBuffer = interop->FrameCommandBuffer();
            (void)interop->EnsureDrawPass();
            if (commandBuffer != nullptr) {
                ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(),
                                                static_cast<VkCommandBuffer>(commandBuffer));
            }
        }
    } else {
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }
}

void ImGuiBackend::OnRawEvent(void* user, const void* rawEvent) {
    (void)user;
    if (rawEvent != nullptr) {
        ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(rawEvent));
    }
}

ImTextureRef ImGuiBackend::ToTexture(const gs::ITexture* texture) {
    if (gs::ActiveApi() == gs::GraphicsApi::Vulkan) {
        if (texture == nullptr) {
            WarnPreviewUnavailableOnce(texture, "纹理为空");
            return ImTextureRef();
        }
        auto* interop = dynamic_cast<gs::IVulkanInterop*>(gs::ActiveBackend());
        void* view = nullptr;
        int layout = 0;
        if (interop == nullptr ||
            !interop->GetTexturePreview(texture, &view, &layout) || view == nullptr) {
            WarnPreviewUnavailableOnce(texture, "后端未提供可采样的图像视图（需 sampleable 离屏目标或 VK 纹理）");
            return ImTextureRef();
        }

        const auto found = g_VkPreviewCache.find(texture);
        if (found != g_VkPreviewCache.end()) {
            if (found->second.view == view && found->second.textureId != 0) {
                return ImTextureRef(found->second.textureId);
            }
            // 视图已换新（FBO Resize/重建）：旧描述符可能仍被上一帧命令缓冲引用，
            // 先等 GPU 空闲再归还，随后重新注册新视图对应的描述符。
            if (found->second.textureId != 0) {
                if (!interop->WaitIdle()) {
                    WarnPreviewUnavailableOnce(texture, "等待 GPU 空闲失败，旧描述符未能及时归还");
                }
                ImGui_ImplVulkan_RemoveTexture(
                    reinterpret_cast<VkDescriptorSet>(
                        static_cast<uintptr_t>(found->second.textureId)));
            }
            g_VkPreviewCache.erase(found);
        }

        const VkDescriptorSet descriptor =
            ImGui_ImplVulkan_AddTexture(reinterpret_cast<VkImageView>(view),
                                        static_cast<VkImageLayout>(layout));
        if (descriptor == VK_NULL_HANDLE) {
            WarnPreviewUnavailableOnce(texture, "描述符池分配失败（容量不足）");
            return ImTextureRef();
        }
        const auto textureId =
            static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(descriptor));
        g_VkPreviewCache.emplace(texture, VkPreviewEntry{view, textureId});
        return ImTextureRef(textureId);
    }
    const u64 nativeId = (texture != nullptr) ? texture->NativeId() : 0;
    return ImTextureRef(static_cast<ImTextureID>(nativeId));
}

void ImGuiBackend::RefreshVulkanSwapchainDependentState() {
    auto* interop = dynamic_cast<gs::IVulkanInterop*>(gs::ActiveBackend());
    if (interop == nullptr) {
        return;
    }
    const unsigned long long generation = interop->SwapchainGeneration();
    if (generation == m_VkSwapchainGeneration) {
        return;
    }

    // 交换链重建后默认 render pass 会换新（旧 pass 已销毁）：ImGui 的主管线仍绑定旧 pass，
    // 不重建的话后续 ImGui 绘制会与当前 pass 不兼容。
    gs::IVulkanInterop::InitInfo ni{};
    if (!interop->QueryInitInfo(ni) || ni.defaultRenderPass == nullptr) {
        GS_LOG_WARN("ImGui Vulkan: 交换链重建后代数={}，但互操作信息不可用，主管线未重建",
                    generation);
        return;
    }
    const unsigned minImageCount = ni.minImageCount >= 2 ? ni.minImageCount : 2;
    if (minImageCount != m_VkMinImageCount) {
        // ImGui 要求重建前等设备空闲并清空窗口渲染缓冲（SetMinImageCount 内部处理）。
        ImGui_ImplVulkan_SetMinImageCount(minImageCount);
        m_VkMinImageCount = minImageCount;
    }
    ImGui_ImplVulkan_PipelineInfo pipelineInfo{};
    pipelineInfo.RenderPass = static_cast<VkRenderPass>(ni.defaultRenderPass);
    pipelineInfo.Subpass = 0;
    pipelineInfo.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ImGui_ImplVulkan_CreateMainPipeline(&pipelineInfo);
    const bool passChanged = (m_VkRenderPass != ni.defaultRenderPass);
    m_VkRenderPass = ni.defaultRenderPass;
    m_VkSwapchainGeneration = generation;
    if (passChanged) {
        GS_LOG_INFO("ImGui Vulkan: 交换链已重建（代数 {}），已按新默认 render pass 重建主管线",
                    generation);
    }
}

bool ImGuiBackend::LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    const std::string fontPath = AssetPaths::PathOf(kFontRelativePath);

    // 用 FileSystem::Exists 而非 std::filesystem::exists：前者把 UTF-8 路径转宽字符，
    // exe/assets 位于中文路径下也能找到字体（后者按系统代码页解码 UTF-8 窄串会找不到）。
    const bool exists = !fontPath.empty() && gs::FileSystem::Exists(fontPath);
    if (exists) {
        // 不能直接 AddFontFromFileTTF：它在 Windows 内部用窄字符 fopen(filename, "rb")，
        // UTF-8 路径只要含非 ASCII 字符（中文、全角/长破折号等）就按系统代码页解码失败并触发断言。
        // 这里先用 FileSystem::ReadBinary（UTF-8→宽字符）读入字节，再走 AddFontFromMemoryTTF；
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
                GS_LOG_INFO("编辑器字体已加载: {}", fontPath);
                return true;
            }
            GS_LOG_ERROR("编辑器字体解析失败: {}（回退 ImGui 默认字体）", fontPath);
        } else {
            GS_LOG_ERROR("编辑器字体读取失败: {}（回退 ImGui 默认字体）", fontPath);
        }
    }

    io.Fonts->AddFontDefault();
    GS_LOG_WARN("编辑器中文字体不可用: {}（回退 ImGui 默认字体，界面中文可能显示为问号）",
                fontPath.empty() ? "未找到 assets 根目录" : fontPath);
    return false;
}

} // namespace gs::editor
