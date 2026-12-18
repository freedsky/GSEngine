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
#include "shell/Scene3DLayer.h"

int main(int argc, char** argv) {
    // 必须早于任何日志输出：否则建窗前的日志会按系统代码页（GBK）解码。
    gs::EnableUtf8Console();
    gs::Log::Init();

    // 图形后端可由命令行覆盖：--api=auto|vulkan|opengl（默认 auto = Vulkan 优先，失败回退 OpenGL）。
    // 场景切换：--scene=2d（默认，M6 基线 2D 画面）| --scene=3d（3D 示例 + 2D HUD 叠加）。
    gs::GraphicsApi api = gs::GraphicsApi::Auto;
    bool scene3d = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        constexpr std::string_view kApiPrefix = "--api=";
        constexpr std::string_view kScenePrefix = "--scene=";
        if (arg.starts_with(kApiPrefix)) {
            const std::string_view value = arg.substr(kApiPrefix.size());
            if (!gs::ParseGraphicsApi(value, api)) {
                GS_LOG_ERROR("无法识别的图形 API 参数: {}（可用: auto|vulkan|opengl），回退到 auto",
                             arg);
                api = gs::GraphicsApi::Auto;
            }
        } else if (arg.starts_with(kScenePrefix)) {
            const std::string_view value = arg.substr(kScenePrefix.size());
            if (value == "3d") {
                scene3d = true;
            } else if (value == "2d") {
                scene3d = false;
            } else {
                GS_LOG_ERROR("无法识别的场景参数: {}（可用: 2d|3d），回退到 2d", arg);
                scene3d = false;
            }
        }
    }

    {
        gs::AppConfig config{
            .width = 1280,
            .height = 720,
            .title = scene3d ? "GSEngine 3D" : "GSEngine Shell",
            // 2D 示例：320×240 是这类 JRPG 的原生分辨率，整数 3 倍放大到 1280×720。
            // 3D 示例：1280×720 原生分辨率 + 深度附件（3D 需要深度测试）。
            .virtualWidth = scene3d ? 1280 : 320,
            .virtualHeight = scene3d ? 720 : 240,
            .depthBuffer = scene3d,
            .api = api,
        };

        gs::Application app(config);

        if (!app.IsValid()) {
            GS_LOG_ERROR("Application 初始化失败，退出");
            gs::Log::Shutdown();
            return 1;
        }

        auto consoleLayer = std::make_unique<gs::ConsoleLayer>();
        gs::RegisterAppCommands(consoleLayer->GetConsole(), app);
        gs::RegisterProfilerCommands(consoleLayer->GetConsole());

        if (scene3d) {
            app.PushLayer(std::make_unique<gs::Scene3DLayer>());
        } else {
            app.PushLayer(std::make_unique<gs::EngineShellLayer>());
        }
        app.PushOverlay(std::move(consoleLayer));

        app.Run();
    }

    GS_LOG_INFO("Application 已销毁，进程退出");
    gs::Log::Shutdown();
    return 0;
}
