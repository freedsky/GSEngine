# src/tools —— 项目自带工具

本目录放项目专属工具源码（数据迁移、对照表生成、回归脚本等），可依赖 `src/systems`，不进入框架公共层。

约束（设计 §二、§六）：
- 某个项目专用的复刻/提取工具必须留在本项目 `src/tools`，禁止混入 `src/core`、`src/systems`；
- 数据表校验/迁移工具可复用 `jrpg::TableLoader` 与 `jrpg::SaveManager`。

本目录当前为空（M0 范围只落目录规范）。
