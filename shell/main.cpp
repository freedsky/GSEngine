// GSEngine 宿主入口：Application + 一个"能开机"的层。
//
// 引擎的能力全部通过 Layer 扩展，main 只负责配置与启动 ——
// 这里没有一行玩法代码，换成一个真正的游戏层时，这个文件基本不用改。

#include <memory>
#include <string_view>

#include "app/AppCommands.h"
#include "app/Application.h"
#include "app/ConsoleLayer.h"
#include "core/Log.h"
#include "foundation/ProfilerCommands.h"
#include "platform/Console.h"
#include "render/GraphicsApi.h"
#include "shell/EngineShellLayer.h"

int main(int argc, char** argv) {
    // 必须早于任何日志输出：否则建窗前的日志会按系统代码页（GBK）解码。
    gs::EnableUtf8Console();
    gs::Log::Init();

    // 图形后端可由命令行覆盖：--api=auto|vulkan|opengl（默认 auto = Vulkan 优先，失败回退 OpenGL）。
    gs::GraphicsApi api = gs::GraphicsApi::Auto;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        constexpr std::string_view kApiPrefix = "--api=";
        if (arg.starts_with(kApiPrefix)) {
            const std::string_view value = arg.substr(kApiPrefix.size());
            if (!gs::ParseGraphicsApi(value, api)) {
                GS_LOG_ERROR("无法识别的图形 API 参数: {}（可用: auto|vulkan|opengl），回退到 auto",
                             arg);
                api = gs::GraphicsApi::Auto;
            }
        }
    }

    {
        gs::Application app({
            .width = 1280,
            .height = 720,
            .title = "GSEngine Shell",
            // 320×240 是这类 JRPG 的原生分辨率，整数 3 倍放大到 1280×720。
            .virtualWidth = 320,
            .virtualHeight = 240,
            .api = api,
        });

        if (!app.IsValid()) {
            GS_LOG_ERROR("Application 初始化失败，退出");
            gs::Log::Shutdown();
            return 1;
        }

        auto consoleLayer = std::make_unique<gs::ConsoleLayer>();
        gs::RegisterAppCommands(consoleLayer->GetConsole(), app);
        gs::RegisterProfilerCommands(consoleLayer->GetConsole());

        app.PushLayer(std::make_unique<gs::EngineShellLayer>());
        app.PushOverlay(std::move(consoleLayer));

        app.Run();
    }

    GS_LOG_INFO("Application 已销毁，进程退出");
    gs::Log::Shutdown();
    return 0;
}
