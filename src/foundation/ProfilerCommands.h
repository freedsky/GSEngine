#pragma once

// ---- Profiler 的控制台入口（M5.1 的收尾）------------------------------------
//
// 为什么单独一个文件而不是塞进 Profiler：
//   `core/Profiler` 不认识 `Console`，也不该认识——core 是最底层，
//   反过来依赖 foundation 会形成环。这里用一个自由函数把两者粘起来，
//   依赖方向仍然是 app/foundation → core。
//
// 命令（全部挂在 `prof` 下面，控制台的命令表是平铺的，没必要占四个名字）：
//
//   prof                 当前状态：开关、已记录帧数、平均帧时间、最近一帧最重的几段
//   prof on | off        开关采样（关掉后 ProfileScope 只剩一次分支判断）
//   prof save [路径]      导出最近 240 帧到 CSV，默认写 profiler.csv（当前工作目录）
//   prof reset           清空缓冲（改完代码重新测时用，免得旧帧混进统计）
//
// 为什么"默认 240 帧"：那是环形缓冲的容量（约 4 秒 @60fps）。
// 导出更多没有意义——更旧的已经被覆盖了。

namespace eva {

class Console;

// 注册 `prof` 命令。重复注册会覆盖旧实现（Console 的约定）。
void RegisterProfilerCommands(Console& console);

} // namespace eva
