#include "app/AppCommands.h"

#include "app/Application.h"
#include "foundation/Console.h"

#include <format>
#include <string>
#include <vector>

namespace eva {

void RegisterAppCommands(Console& console, Application& app) {
    console.Register("quit", "quit          退出程序",
                     [&app](Console& out, const std::vector<std::string>&) {
                         // 先打印再关：Close() 之后主循环可能在下一帧就退出，
                         // 反过来写这条提示永远看不到。
                         out.Print("正在退出…");
                         app.Close();
                     });

    console.Register(
        "targetfps", "targetfps N   帧率上限，0=不限",
        [&app](Console& out, const std::vector<std::string>& args) {
            // ---- 无参：报告当前值 ----
            if (args.empty()) {
                const int fps = app.TargetFps();
                if (fps <= 0) {
                    out.Print("帧率上限: 不限（帧率可能超过刷新率，多渲染的那一遍会被覆盖丢弃）");
                } else {
                    out.Print(std::format("帧率上限: {} fps（预算 {:.2f} ms/帧）",
                                          fps, 1000.0 / static_cast<double>(fps)));
                }
                return;
            }

            int requested = 0;
            if (!ParseInt(args[0], &requested)) {
                // 与 Console 里其他命令同一个口径：解析失败就报原文，不静默当 0。
                out.Print(std::format("targetfps: \"{}\" 不是整数", args[0]));
                return;
            }
            if (requested < 0) {
                // 负数不夹成 0：`targetfps -60` 多半是手滑，明确报错比悄悄变成"不限"好。
                out.Print("targetfps: 不能为负数（0 表示不限）");
                return;
            }

            app.SetTargetFps(requested);
            const int applied = app.TargetFps();

            // 夹过就明说，别让用户以为设的是 5000 而实际是 1000。
            if (applied != requested) {
                out.Print(std::format("targetfps: {} 超出上限，按 {} 处理",
                                      requested, applied));
            }

            if (applied <= 0) {
                out.Print("帧率上限: 不限（帧率可能超过刷新率，多渲染的那一遍会被覆盖丢弃）");
            } else {
                out.Print(std::format("帧率上限: {} fps（预算 {:.2f} ms/帧）",
                                      applied, 1000.0 / static_cast<double>(applied)));
            }
        });
}

} // namespace eva
