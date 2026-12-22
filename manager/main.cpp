// GSEngine 项目管理器入口：Application + ManagerLayer（独立 exe，链接 GSEngine.lib）。
//
// 方案书 §6.1 形态 B：与编辑器分进程，不阻塞编辑器；M4 起通过 --project 协议打开项目编辑器。
// 仅支持 OpenGL（与编辑器一致）。

#include <memory>

#include "app/Application.h"
#include "core/Log.h"
#include "manager/ManagerLayer.h"
#include "platform/Console.h"
#include "render/GraphicsApi.h"

int main() {
    gs::EnableUtf8Console();
    gs::Log::Init();

    int exitCode = 0;
    {
        gs::AppConfig config{
            .width = 1180,
            .height = 740,
            .title = "GSEngine Manager",
            .api = gs::GraphicsApi::OpenGL,
        };
        gs::Application app(config);
        if (!app.IsValid()) {
            GS_LOG_ERROR("管理器: Application 初始化失败，退出");
            exitCode = 1;
        } else {
            app.PushLayer(std::make_unique<gs::manager::ManagerLayer>());
            app.Run();
        }
    }

    gs::Log::Shutdown();
    return exitCode;
}
