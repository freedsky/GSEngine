// GSEngine 宿主入口：Application + 一个"能开机"的层。
//
// 引擎的能力全部通过 Layer 扩展，main 只负责配置与启动 ——
// 这里没有一行玩法代码，换成一个真正的游戏层时，这个文件基本不用改。

#include <memory>

#include "app/AppCommands.h"
#include "app/Application.h"
#include "app/ConsoleLayer.h"
#include "core/Log.h"
#include "foundation/ProfilerCommands.h"
#include "platform/Console.h"
#include "shell/EngineShellLayer.h"

int main() {
    // 必须早于任何日志输出：否则建窗前的日志会按系统代码页（GBK）解码。
    eva::EnableUtf8Console();
    eva::Log::Init();

    {
        eva::Application app({
            .width = 1280,
            .height = 720,
            .title = "GSEngine Shell",
            // 320×240 是这类 JRPG 的原生分辨率，整数 3 倍放大到 1280×720。
            .virtualWidth = 320,
            .virtualHeight = 240,
        });

        if (!app.IsValid()) {
            EVA_LOG_ERROR("Application 初始化失败，退出");
            eva::Log::Shutdown();
            return 1;
        }

        auto consoleLayer = std::make_unique<eva::ConsoleLayer>();
        eva::RegisterAppCommands(consoleLayer->GetConsole(), app);
        eva::RegisterProfilerCommands(consoleLayer->GetConsole());

        app.PushLayer(std::make_unique<gs::EngineShellLayer>());
        app.PushOverlay(std::move(consoleLayer));

        app.Run();
    }

    EVA_LOG_INFO("Application 已销毁，进程退出");
    eva::Log::Shutdown();
    return 0;
}
