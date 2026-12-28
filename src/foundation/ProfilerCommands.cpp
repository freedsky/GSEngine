#include "foundation/ProfilerCommands.h"

#include <algorithm>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "core/Profiler.h"
#include "foundation/Console.h"

namespace gs {
namespace {

// 状态里列出最重的几段。5 是"一眼能看完"的上限：再多，控制台一屏就放不下，
// 而且真正拖慢帧率的通常就是那一两段。
constexpr std::size_t kTopRegions = 5;

// 默认导出路径：当前工作目录。Sandbox 的 CWD 通常是 exe 所在目录，
// 所以文件会落在 VS 的输出目录里——日志里会把**绝对路径**打出来，省得去找。
constexpr const char* kDefaultCsvPath = "profiler.csv";

void PrintStatus(Console& console) {
    Profiler& profiler = Profiler::Get();

    console.Print(std::format("Profiler: {} | 帧 {} | 平均 {:.2f}ms",
                              profiler.IsEnabled() ? "开" : "关", profiler.FrameCount(),
                              profiler.AverageFrameMs(Profiler::kMaxFrames)));

    const FrameData* last = profiler.LastFrame();
    if (last == nullptr) {
        console.Print("（还没有完整帧：FrameMark 尚未跑过一整帧）");
        return;
    }

    // 拷贝再排序：LastFrame 返回的是内部数据的只读视图，不能直接排。
    std::vector<ProfileSample> regions = last->samples;
    if (regions.empty()) {
        console.Print(std::format("最近一帧 {:.2f}ms，没有任何区段（没有插桩或全被跳过）",
                                  last->frameMs));
        return;
    }

    const std::size_t shown = std::min(kTopRegions, regions.size());
    std::partial_sort(regions.begin(), regions.begin() + static_cast<std::ptrdiff_t>(shown),
                      regions.end(), [](const ProfileSample& a, const ProfileSample& b) {
                          return a.durationMs > b.durationMs;
                      });

    console.Print(std::format("最近一帧 {:.2f}ms，最重的 {} / {} 段：", last->frameMs, shown,
                              regions.size()));
    for (std::size_t i = 0; i < shown; ++i) {
        const ProfileSample& sample = regions[i];
        // 缩进按深度：嵌套区段看得出来谁在谁里面（CSV 里也是同一套 depth 语义）。
        const std::string indent(static_cast<std::size_t>(sample.depth) * 2, ' ');
        console.Print(std::format("  {}{:<22} {:6.2f}ms", indent, sample.name,
                                  sample.durationMs));
    }
}

void CommandProf(Console& console, const std::vector<std::string>& args,
                 const RenderStatsReport& renderReport, const WorldStatsReport& worldReport) {
    Profiler& profiler = Profiler::Get();

    if (args.empty()) {
        PrintStatus(console);
        return;
    }

    const std::string& sub = args[0];
    if (sub == "render") {
        if (renderReport) {
            renderReport(console);
        } else {
            console.Print("Profiler: 当前宿主未接入渲染统计（prof render 需要编辑器等宿主注入回调）");
        }
        return;
    }
    if (sub == "world") {
        if (worldReport) {
            worldReport(console);
        } else {
            console.Print("Profiler: 当前宿主未接入世界流送统计（prof world 需要编辑器等宿主注入回调）");
        }
        return;
    }
    if (sub == "on") {
        profiler.SetEnabled(true);
        console.Print("Profiler: 采样已开启");
        return;
    }
    if (sub == "off") {
        profiler.SetEnabled(false);
        console.Print("Profiler: 采样已关闭（已有数据仍在缓冲里，prof save 照样能导出）");
        return;
    }
    if (sub == "reset") {
        profiler.Reset();
        console.Print("Profiler: 缓冲已清空");
        return;
    }
    if (sub == "save") {
        const std::string path = (args.size() >= 2) ? args[1] : std::string{kDefaultCsvPath};
        if (profiler.SaveCsv(path)) {
            console.Print(std::format("Profiler: 已写入 {}（frame,frameMs,sample,depth,durationMs）",
                                      path));
        } else {
            // SaveCsv 自己已经打了 WARN（没数据 / 写不进去），这里只补一句人话。
            console.Print("Profiler: 导出失败，看日志里那条 WARN");
        }
        return;
    }

    console.Print(std::format("未知子命令: prof {}（可用 on / off / save / reset / render / world）",
                              sub));
}

} // namespace

void RegisterProfilerCommands(Console& console, RenderStatsReport renderReport,
                              WorldStatsReport worldReport) {
    console.Register(
        "prof",
        "prof [on|off|save|reset|render|world]   性能采样：无参数看状态，render 看 3D 渲染统计，"
        "world 看世界流送统计",
        [report = std::move(renderReport), worldReport = std::move(worldReport)](
            Console& out, const std::vector<std::string>& args) {
            CommandProf(out, args, report, worldReport);
        });
}

} // namespace gs
