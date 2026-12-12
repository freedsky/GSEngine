#pragma once

// 引擎侧控制台命令：与具体游戏内容无关、每个游戏都用得上的那几条。
//
// 分工：
//   app/AppCommands      引擎能力（退出、限速…）—— 需要 Application&
//   foundation/*Commands 通用工具（prof…）—— 不依赖 Application
//   game/*Layer          游戏内容命令（reload、tp、give…）由各自的层注册
//
// 之所以不塞进 Application 自己：Application 是组合根，不认识 Console
// （它的 .cpp 里没有一行 foundation/ 的包含）。保持这个方向，依赖图才是一棵树。

namespace eva {

class Application;
class Console;

// 注册 quit / targetfps。
//
// 收引用不收指针：调用方（main）必须保证两者在 Run() 期间都活着，
// 这是唯一合理的用法；用指针只会让实现里多出一堆没有意义的判空。
void RegisterAppCommands(Console& console, Application& app);

} // namespace eva
