#pragma once

namespace eva {

// 把控制台输入/输出切换到 UTF-8。
// Windows 下设置代码页 65001；其他平台为空实现（终端通常已是 UTF-8）。
//
// 必须在任何日志输出之前调用——建议放在 main 的第一行。
// 重复调用安全（幂等）。
void EnableUtf8Console() noexcept;

} // namespace eva
