#pragma once

#include <functional>

// ---- Profiler 的控制台入口（M5.1 的收尾；M15.6 追加 prof render）------------
//
// 为什么单独一个文件而不是塞进 Profiler：
//   `core/Profiler` 不认识 `Console`，也不该认识——core 是最底层，
//   反过来依赖 foundation 会形成环。这里用一个自由函数把两者粘起来，
//   依赖方向仍然是 app/foundation → core。
//
// 命令（全部挂在 `prof` 下面，控制台的命令表是平铺的，没必要占五个名字）：
//
//   prof                 当前状态：开关、已记录帧数、平均帧时间、最近一帧最重的几段
//   prof on | off        开关采样（关掉后 ProfileScope 只剩一次分支判断）
//   prof save [路径]      导出最近 240 帧到 CSV，默认写 profiler.csv（当前工作目录）
//   prof reset           清空缓冲（改完代码重新测时用，免得旧帧混进统计）
//   prof render          最近一帧 3D 渲染统计（逐 pass GPU 计时 / draw 计数 / 后处理与资源）
//                        ——宿主经 RegisterProfilerCommands 的报告回调提供（foundation 不认识
//                        渲染器与场景视图；没有注入回调时只提示"当前宿主未接入"）
//   prof world           M16.5 世界流送统计（各态计数 / 队列深度 / 本帧与峰值 / 累计 / 运行态）
//                        ——同上，由编辑器等宿主注入回调；非世界模式时提示当前未进入世界
//
// 为什么"默认 240 帧"：那是环形缓冲的容量（约 4 秒 @60fps）。
// 导出更多没有意义——更旧的已经被覆盖了。

namespace gs {

class Console;

// `prof render` 的报告回调：宿主把最近一帧 3D 统计打印到 console。
using RenderStatsReport = std::function<void(Console&)>;

// `prof world` 的报告回调：宿主把世界流送统计打印到 console（M16.5）。
using WorldStatsReport = std::function<void(Console&)>;

// 注册 `prof` 命令。重复注册会覆盖旧实现（Console 的约定）。
// renderReport / worldReport 为空时对应子命令打印"当前宿主未接入"。
void RegisterProfilerCommands(Console& console, RenderStatsReport renderReport = nullptr,
                              WorldStatsReport worldReport = nullptr);

} // namespace gs
