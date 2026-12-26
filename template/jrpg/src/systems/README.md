# src/systems —— F1 领域系统（M1 起在此落代码）

本目录预留给纯逻辑领域系统：battlecore / progression / inventory / party / quest / event / encounter / economy。

硬约束（设计 §二）：
- 只依赖 `src/core` 与引擎 SDK 公开头；**禁止** include `src/game` 或任何渲染相关头（render/、foundation/Renderer* 等）；
- 系统之间不直接调用，经 `jrpg::EventBus` / `jrpg::GameStateStack` 协作；
- 零项目词汇：不出现具体游戏名、角色名或专属公式常量（差异走数据表 + 策略注册）；
- 逻辑只产出数据/事件流（如 `StepEvent`），表现层消费；无头可测。

本目录当前为空（M0 范围只落 F0 骨架与测试工程）。
