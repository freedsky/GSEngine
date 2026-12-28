#pragma once

// ---- WorldReport（M16.5 世界流送观测报告）-------------------------------------
// 把 WorldHost / StreamScheduler 的统计格式化成多行文本：`prof world` 控制台命令与
// 无头自测（WorldEditSelfTest::TestWorldReportConsistency）共用同一实现，保证
// 「面板 / 状态栏 / prof world / 调度器 Stats」展示的是同一份数据。
//
// 内容（每项一行，后续行缩进两格）：
//   1) 世界名 / 锚点 cell / 帧号 / 流送配置（环、延迟、三预算）/ 运行态（运行中 or 已冻结）
//   2) 六态计数 + 常驻（pin）数 + 脏 cell 数
//   3) 队列深度（提交 / 待挂载 / 待卸载 / 待收包）+ 本帧 + 峰值
//   4) 累计（提交 / 解码 / 挂载 / 卸载 / IO 失败 / 挂载失败）+ 运行态 cell / 实体数
//
// core 层：不依赖 imgui / 图形后端。

#include <string>
#include <vector>

namespace gs {
class WorldHost;
}

namespace gs::editor {

// host 必须已 Open（调用方负责非世界模式的提示文案）。
[[nodiscard]] std::vector<std::string> FormatWorldStreamReport(const gs::WorldHost& host);

} // namespace gs::editor
