// GSEngine 编辑器入口：Application + EditorLayer。
//
// 参数：
//   --api=opengl   仅接受 opengl（编辑器一期强制 OpenGL：imgui_impl_vulkan 尚未编入）
//   --open=<path>  启动后打开的场景路径（相对 assets/ 或绝对路径）
//
// 注意：
//   - 不挂 ConsoleLayer（F1 会与 ImGui 抢键，且控制台走引擎自己的文本管线）；
//     命令输入在编辑器的控制台面板（ConsolePanel）。
//   - 不使用 virtualWidth/virtualHeight：编辑器要按窗口实际像素画界面。

#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

#include "app/Application.h"
#include "core/Log.h"
#include "editor/EditorLayer.h"
#include "editor/ui/ConsolePanel.h"
#include "platform/Console.h"
#include "render/GraphicsApi.h"

int main(int argc, char** argv) {
    // 必须早于任何日志输出：否则建窗前的日志会按系统代码页（GBK）解码。
    gs::EnableUtf8Console();
    gs::Log::Init();
    // 尽早安装控制台日志接收器：Application 初始化与图形后端启动日志都能进面板。
    gs::editor::ConsolePanel::InstallLogCapture();

    std::string sceneToOpen;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        constexpr std::string_view kApiPrefix = "--api=";
        constexpr std::string_view kOpenPrefix = "--open=";

        if (arg.starts_with(kApiPrefix)) {
            const std::string_view value = arg.substr(kApiPrefix.size());
            // 编辑器一期只有 OpenGL 后端（imgui_impl_vulkan 未编入）：无论传什么，
            // 宁可启动前给出明确提示，也不让编辑器带着「界面不显示」运行。
            if (value != "opengl" && value != "gl") {
                GS_LOG_WARN("编辑器一期仅支持 OpenGL，忽略 --api={} 并强制使用 OpenGL",
                            std::string{value});
            }
        } else if (arg.starts_with(kOpenPrefix)) {
            sceneToOpen = std::string{arg.substr(kOpenPrefix.size())};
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
            .api = gs::GraphicsApi::OpenGL,
        };

        gs::Application app(config);
        if (!app.IsValid()) {
            GS_LOG_ERROR("编辑器: Application 初始化失败，退出");
            exitCode = 1;
        } else {
            app.PushLayer(std::make_unique<gs::editor::EditorLayer>(std::move(sceneToOpen)));
            app.Run();
        }
    }

    gs::Log::Shutdown();
    return exitCode;
}
