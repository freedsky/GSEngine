#pragma once

// ---- WorldEditSelfTest（M16.4 静态实体进 cell 与往返编辑自测）-----------------
// 纯 CPU、不建窗、不依赖图形设备：`GSEngineEditor.exe --selftest=edit` 入口调用。
// 覆盖：场景打包（按世界中心分 cell / 父子子树整体归位 / 跨 cell 上浮 WARN）、
// 脏 cell 回写（未脏包逐字节不变 / 编辑后重开状态一致 / 跨 cell 移动重算归属）、
// 整场重载后 OnSceneRebuilt 重挂（模拟结构撤销）、播放快照往返（冻结 + 重挂）、
// 选中 pin 与脏 cell 常驻不卸载。
// 返回失败断言数（0 = 全部通过）。

namespace gs::editor {

[[nodiscard]] int RunWorldEditSelfTest();

} // namespace gs::editor
