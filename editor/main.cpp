// GSEngine 编辑器入口：Application + EditorLayer。
//
// 参数：
//   --api=gl|vulkan|auto   图形后端（默认 opengl；auto 由引擎按可用性选择）
//   --open=<path>  启动后打开的场景路径（相对 assets/ 或绝对路径）
//   --project=<dir> 项目模式（M4）：资源根=<dir>/assets（进程内 GS_ASSETS），
//                  editor.settings.json 与 imgui.ini 落 <dir>/.editor，场景保存全在项目内
//   --fixeddt=<秒> 覆盖固定步长（默认 1/60）
//   --maxfixedsteps=<n> 覆盖单帧最大固定步数（默认 5）
//   --version      打印 "GSEngineEditor <commit7>" 后退出（不建窗、不初始化日志；供管理器版本检测）
//
// 注意：
//   - 不挂 ConsoleLayer（F1 会与 ImGui 抢键，且控制台走引擎自己的文本管线）；
//     命令输入在编辑器的控制台面板（ConsolePanel）。
//   - 不使用 virtualWidth/virtualHeight：编辑器要按窗口实际像素画界面。

#include <charconv>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#ifdef CreateWindow
#undef CreateWindow
#endif
#include <shellapi.h>
#pragma comment(lib, "Shell32.lib")
#endif

#include "app/Application.h"
#include "core/Log.h"
#include "editor/EditorLayer.h"
#include "editor/core/ProjectMode.h"
#include "editor/ui/ConsolePanel.h"
#include "platform/Console.h"
#include "render/GraphicsApi.h"

// 编辑器自报版本：构建时由 export_sdk.ps1 注入 GS_ENGINE_COMMIT=<commit7>（MSBuild 走
// /p:GsEngineCommit=，script 通道走 --define）；未注入时回落 dev。宏值是裸 token（如 8ab86e5），
// 用两段 stringize 展开成字符串字面量。
#ifndef GS_ENGINE_COMMIT
#define GS_ENGINE_COMMIT dev
#endif
#define GS_DETAIL_STRINGIFY_(x) #x
#define GS_DETAIL_STRINGIFY(x) GS_DETAIL_STRINGIFY_(x)

namespace {

// 取 UTF-8 命令行参数：CRT 的窄字符 argv 按系统 ANSI 代码页（中文 Windows 为 GBK）转码，
// 项目路径含非 ASCII 字符（中文、— 等）时会变成 GBK 字节，下游一律按 UTF-8 解析就找不到目录。
// Windows 侧直接取 UTF-16 命令行并转 UTF-8，保证从第一行起路径就是 UTF-8。
std::vector<std::string> CollectUtf8Args(int argc, char** argv) {
#if defined(_WIN32)
    int wideCount = 0;
    LPWSTR* wideArgs = CommandLineToArgvW(GetCommandLineW(), &wideCount);
    if (wideArgs != nullptr) {
        std::vector<std::string> args;
        args.reserve(static_cast<std::size_t>(wideCount));
        for (int i = 0; i < wideCount; ++i) {
            const std::wstring_view wide = wideArgs[i];
            const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                                   static_cast<int>(wide.size()), nullptr, 0,
                                                   nullptr, nullptr);
            std::string arg;
            if (length > 0) {
                arg.resize(static_cast<std::size_t>(length), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                    arg.data(), length, nullptr, nullptr);
            }
            args.push_back(std::move(arg));
        }
        LocalFree(wideArgs);
        return args;
    }
#endif
    return std::vector<std::string>(argv, argv + argc);
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args = CollectUtf8Args(argc, argv);
    // 必须早于任何日志输出：否则建窗前的日志会按系统代码页（GBK）解码。
    gs::EnableUtf8Console();
    // --version：自报版本后直接退出（在日志初始化之前，避免向 stdout 混入日志行）。
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--version") {
            std::printf("GSEngineEditor %s\n", GS_DETAIL_STRINGIFY(GS_ENGINE_COMMIT));
            return 0;
        }
    }
    gs::Log::Init();
    // 尽早安装控制台日志接收器：Application 初始化与图形后端启动日志都能进面板。
    gs::editor::ConsolePanel::InstallLogCapture();

    std::string sceneToOpen;
    std::string rawProjectPath;
    bool hasFixedDt = false;
    double fixedDt = 1.0 / 60.0;
    bool hasMaxFixedSteps = false;
    int maxFixedSteps = 5;
    gs::GraphicsApi requestedApi = gs::GraphicsApi::OpenGL; // 默认 GL（不传 --api 行为不变）
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        constexpr std::string_view kApiPrefix = "--api=";
        constexpr std::string_view kOpenPrefix = "--open=";
        constexpr std::string_view kProjectPrefix = "--project=";
        constexpr std::string_view kFixedDtPrefix = "--fixeddt=";
        constexpr std::string_view kMaxStepsPrefix = "--maxfixedsteps=";

        if (arg.starts_with(kApiPrefix)) {
            const std::string_view value = arg.substr(kApiPrefix.size());
            if (value == "opengl" || value == "gl") {
                requestedApi = gs::GraphicsApi::OpenGL;
            } else if (value == "vulkan" || value == "vk") {
                requestedApi = gs::GraphicsApi::Vulkan;
            } else if (value == "auto") {
                requestedApi = gs::GraphicsApi::Auto;
            } else {
                GS_LOG_WARN("无法识别的 --api={}（支持 gl/vulkan/auto），回退 OpenGL",
                            std::string{value});
                requestedApi = gs::GraphicsApi::OpenGL;
            }
        } else if (arg.starts_with(kOpenPrefix)) {
            sceneToOpen = std::string{arg.substr(kOpenPrefix.size())};
        } else if (arg.starts_with(kProjectPrefix)) {
            rawProjectPath = std::string{arg.substr(kProjectPrefix.size())};
        } else if (arg.starts_with(kFixedDtPrefix)) {
            const std::string_view value = arg.substr(kFixedDtPrefix.size());
            double parsed = 0.0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size()) {
                fixedDt = parsed;
                hasFixedDt = true;
            } else {
                GS_LOG_WARN("无法解析 --fixeddt 参数: {}（应为秒数，如 0.0166667）", arg);
            }
        } else if (arg.starts_with(kMaxStepsPrefix)) {
            const std::string_view value = arg.substr(kMaxStepsPrefix.size());
            int parsed = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size()) {
                maxFixedSteps = parsed;
                hasMaxFixedSteps = true;
            } else {
                GS_LOG_WARN("无法解析 --maxfixedsteps 参数: {}（应为整数）", arg);
            }
        }
    }

    // M4 项目模式：必须在创建 Application 之前完成（AssetPaths 首次解析会读 GS_ASSETS，
    // 且 Application 初始化阶段就会打「资源根目录」日志）。
    gs::editor::EditorProjectMode projectMode;
    if (!rawProjectPath.empty()) {
        projectMode = gs::editor::ResolveProjectMode(rawProjectPath);
        if (!projectMode.active) {
            GS_LOG_WARN("编辑器: --project={} 未生效（{}），按传统模式启动",
                        rawProjectPath, projectMode.error);
        } else {
            if (!gs::editor::ApplyProjectModeEnvironment(projectMode)) {
                GS_LOG_WARN("编辑器: 设置 GS_ASSETS 环境变量失败，资源根可能回退自动探测");
            }
            if (!gs::editor::EnsureProjectStateDir(projectMode)) {
                GS_LOG_WARN("编辑器: 项目状态目录不可用，editor.settings.json/imgui.ini 回退 exe 同目录");
            }
            GS_LOG_INFO("编辑器项目模式: 项目={}（{}） | 资源根={} | 状态目录={}", projectMode.projectName,
                        projectMode.projectDir, projectMode.assetsDir,
                        projectMode.stateDir.empty() ? std::string{"(exe 同目录)"}
                                                     : projectMode.stateDir);
        }
    }

    int exitCode = 0;
    {
        gs::AppConfig config{
            .width = 1600,
            .height = 900,
            .title = "GSEngine Editor",
            .virtualWidth = 0,
            .virtualHeight = 0,
            .depthBuffer = false,
            .api = requestedApi,
        };
        if (hasFixedDt) {
            config.fixedDt = fixedDt;
        }
        if (hasMaxFixedSteps) {
            config.maxFixedSteps = maxFixedSteps;
        }

        gs::Application app(config);
        if (!app.IsValid()) {
            GS_LOG_ERROR("编辑器: Application 初始化失败，退出");
            exitCode = 1;
        } else {
            app.PushLayer(std::make_unique<gs::editor::EditorLayer>(std::move(sceneToOpen),
                                                                    std::move(projectMode)));
            app.Run();
        }
    }

    gs::Log::Shutdown();
    return exitCode;
}
