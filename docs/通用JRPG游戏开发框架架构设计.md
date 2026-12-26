# 通用 JRPG 游戏开发框架架构设计（GSJRPG Framework）

> 版本：v1.1（2026-12-26）：框架定位为纯项目侧资产（不并入引擎）；数据表/存档结构移交框架接管，引擎仅留通用解析接口；保留「管理器建项目带 JRPG 模板」的工具链结合点。
> 读者：GSEngine 引擎作者 / 基于引擎开发的每个 JRPG 项目
> 关联文档：`引擎核心框架梳理.md`、`游戏工程隔离方案计划书.md`、异度装甲项目《项目里程碑.md》
> 前置事实：本设计基于对 `src/`、`editor/`、`manager/`、`gs-sdk/` 与引擎方案文档的审读独立论证，不依赖任何历史游戏项目。

---

## 一、定位：框架在生态中的位置

```
┌─────────────────────────────────────────────┐
│ 游戏项目（异度装甲 / 未来新 IP …）              │  ← 内容+玩法决策：数据表、公式参数、剧情、美术
├─────────────────────────────────────────────┤
│ GSJRPG 通用框架（本项目标）                    │  ← 机制：战斗内核、事件/任务、存档协议、UI骨架…
├─────────────────────────────────────────────┤
│ GSEngine SDK（gs-sdk://commit7 快照）          │  ← 平台：渲染/物理/音频/UI基元/场景/输入/通用JSON解析/文件IO
└─────────────────────────────────────────────┘
        单向依赖：游戏 → 框架 → SDK（公开头），反向禁止
```

**框架是什么**：一套可复用的 JRPG 机制库 + 工程规范 + 项目模板。任何 JRPG 项目拿到「引擎 SDK + 框架」即可开始做内容，不需要重新发明回合调度、存档迁移、对话解释器。

**框架不是什么**：
- 不是引擎的一部分——不碰 `src/`（引擎铁律：Layer 唯一扩展点、单向流水）；
- 不是某个游戏的玩法层——异度装甲的公式、剧情、数值属于项目层；
- 不是通用游戏引擎替代品——不做渲染器、不做物理、不做脚本虚拟机；
- **永远不是引擎的一部分**——框架只存在于游戏项目侧，不并入、不上提 `src/`；与引擎的唯一结合点是「管理器建项目时可选带 JRPG 框架模板」。

**两种形态（演进，不是二选一）**：

| 阶段 | 形态 | 触发条件 |
|---|---|---|
| 阶段1（现在） | 框架源码随异度装甲工程走（工程内 `src/core` + `src/systems` 目录），靠目录纪律与无头测试目标保持通用性 | 首个项目，避免过早抽象 |
| 阶段2 | 抽为独立仓库 + 自定版本发布；管理器 `create_project` 增加「JRPG 模板」变体，建项目时自动铺好框架骨架（复用工程隔离机制，但框架是独立版本轨，与引擎 SDK 版本互不绑定） | 第二个 JRPG 项目立项时 |

---

## 二、设计原则

1. **机制与内容分离**——框架只提供机制（状态机、管线、解释器、协议），玩法决策全部经「数据 + 接口注入 + 策略注册」进入项目。这是兼容「复刻改造」与「新 IP」两类项目的根本机制（见 §六）。
2. **systems 零项目词汇、零渲染依赖**——`systems/` 禁止 include `game/`，battlecore 纯数值时序、同种子可复现。这是回归测试与逻辑先行的地基，以独立目录 + 评审规则 + 独立编译目标强制。
3. **逻辑用输出流驱动表现，不反向调用**——核心战斗不发「播放动画」指令，只产 `StepEvent` 流；表现层订阅消费。这是逻辑先行（异度装甲 M1 无美术跑通）和回归测试的共同前提。
4. **结构归游戏侧，引擎只留通用解析接口**——数据表与存档的**结构定义权在框架/项目**（不同游戏 schema 必然不同），引擎侧只保留与结构无关的通用能力：JSON 文本解析、文件读写、原子落盘。引擎现有 DataTable/SaveGame 中"结构假设"部分由框架接管（见 §五），对引擎的诉求是把"格式解析"与"结构语义"解耦，而非引擎认识任何游戏结构。
5. **尊重引擎铁律**——不改 `src/`、游戏事件不用引擎封闭 `EventType` 枚举（框架自建事件总线）、不依赖未导出物理后端头（经门面接口）、时间语义自建逻辑时钟。
6. **缺口吸收层可替换**——引擎已列入 P1 的短板（RenderPipeline 编排、WorldToScreen 公开化等），框架做薄层顶住，并标注「引擎落地后回退删除」，防止薄层变永久债。
7. **不过早抽象**——无依赖注入容器、无插件系统、无脚本 VM。接口注入 + 工厂注册 + 目录纪律三件套足够支撑到第三个项目。

---

## 三、总体架构

```
游戏工程
├── src/
│   ├── core/          F0 框架运行时基础（零项目词汇，零渲染）
│   ├── systems/       F1 领域系统（纯逻辑，无头可测，零项目词汇）
│   ├── game/          F2 表现与玩法装配（可触渲染/音频/UI）
│   └── tools/         项目自带工具（数据迁移、回归对照，可依赖 systems）
├── assets/data/       F3 数据层（全部数值/内容表，schema 由框架定义）
├── assets/scenes/     场景（编辑器产出）
└── tests/             无头测试工程（独立编译目标，只依赖 core+systems）
```

依赖规则（单向）：`game → systems → core`；`tools → systems`；`tests → core+systems`；**systems 永不可见 game / 引擎渲染头文件**。

### F0 · core —— 框架运行时基础

| 模块 | 职责 | 为什么框架必须管 |
|---|---|---|
| `GameContext` | 框架级上下文：持有事件总线、RNG、逻辑时钟、各 system 实例；随 Layer 创建销毁，禁新增全局单例 | 引擎已自认全局静态状态多（框架梳理 P0 短板），框架层不再加码，并为无头测试提供隔离点 |
| `EventBus` | 类型安全发布/订阅，事件 ID 框架自管 | 引擎 `EventType` 是封闭枚举不宜扩玩法事件 |
| `LogicClock` | 统一逻辑时间：暂停/倍速/固定步语义，包装引擎 fixedDt | 引擎两套固定步配置未收口（T1-A）；战斗演出要 timeScale |
| `Rng` | 可播种、可记录序列、可重放的随机数 | 战斗可复现 = 回归测试的根基 |
| `GameStateStack` | 游戏状态栈：title/field/battle/menu/dialogue，push=挂起上层，pop=恢复 | 与引擎 SceneManager 栈语义对齐但独立于场景，保证「战斗挂起探索」的状态可存档 |
| `SaveManager + ISaveFragment` | 存档结构完全由框架/项目定义：`{结构版本, 游戏版本, savedAt, payload:{各系统分节}}`；每个 system 实现 `Save(Json&)/Restore(Json&, fromVer)`，框架装配整档并执行版本迁移链；落盘只用引擎的文件 IO（原子写为框架自实现或复用其无结构假设部分） | 不同游戏存档结构必然不同，结构定义权必须在游戏侧；引擎不认识任何存档语义 |
| `TableLoader` | 数据表装载器：JSON 文本 → 按框架 schema 校验（版本号字段、必填列、枚举白名单、未使用键反查） → 只读行视图 | 表结构由各游戏定义，引擎只保留通用 JSON 解析接口；校验规则属框架 JRPG 领域知识 |
| `Registry<T>` | 轻量类型工厂注册（公式阶段、op、条件、策略的注册表） | 引擎禁全局自注册，注册动作集中 GameContext 初始化期完成 |

### F1 · systems —— 领域系统（框架的主体）

八个系统，彼此**不直接调用**，经 EventBus + GameStateStack 衔接，各自持有数据快照：

| 系统 | 职责 | 通用性设计（关键接口） |
|---|---|---|
| `battlecore` | 战斗状态机 + 回合规划 + 结算管线 + 敌方 AI | 三个可替换策略位：① **TurnResolver**（回合调度：预置 `ATBGauge`〔条满停表/tick 计时，异度模式〕、`SpeedOrder`〔速度排序，DQ/经典FF模式〕、`TimelineATC`〔半即时，如 Xenoblade〕，项目可注册新策略）；② **DamagePipeline**（有序阶段数组：命中→减伤→基础伤害→修正→元素→状态→掉落判定，每阶段一个注册类，参数全走数据表）；③ **EnemyAI**（数据驱动 FSM：状态闸门→条件评估→阶段行动集加权选招+反击注册表——异度装甲拆解的形态就是通用形态）。输入 `BattleConfig{单位快照+规则参数+seed}`，输出 `StepEvent` 流 |
| `progression` | 成长曲线求值、经验分配、习得判定 | 曲线模型 `(growth, base)` 双参分段求值为默认实现之一；**习得判定=门槛集求值**（等级/熟练度/物品/剧情 flag 任意组合），异度的「等级+熟练度双门槛」只是门槛集的一种配置 |
| `inventory` | 物品/装备/货币；装备效果=「效果枚举+数值」两字段模型 | 效果枚举由项目扩展注册，框架只定结构 |
| `party` | 队伍编成、可用/离场状态、跨系统单位快照工厂 | 出「参战单位快照」给 battlecore，保证战斗系统不引用养成系统 |
| `quest` | 任务状态机（未接/进行/分支/完成/失败）+ 全局 flag 空间 | 与原版 mapvars 式的开关变量模型同构 |
| `event` | 对话/演出/触发脚本解释器：JSON op 序列 + 条件集，经 `IEventWorld` 接口注入世界能力（说话、给物品、开战斗、切场景、放 BGM…由 game 层实现） | op/条件均为开放注册；框架自带 JRPG 常用 op 集（~20 个起步），项目可扩 |
| `encounter` | 遭遇解析：区域遭遇表 × 触发方式（计步/明雷/剧情）→ BattleConfig 工厂 | 战斗与探索之间唯一的合法数据通道 |
| `economy` | 商店/定价/掉落期望的校验工具（可选启用） | 压轴平衡期才需要，但接口先留 |

### F2 · game —— 表现与玩法装配

| 模块 | 职责 |
|---|---|
| `JRPGRuntime : gs::Layer` | 引擎唯一扩展点的框架实现：组装 GameContext、注册全部组件/op/策略、路由输入与引擎事件、驱动 LogicClock。项目 main 只 push 它 |
| `RenderOrchestrator` | 3D→2D→UI→黑幕过渡的渲染编排薄层（**标注：引擎 RenderPipeline 落地后回退删除**）；WorldToScreen 投影封装（世界锚点飘字/血条——引擎无半透明时的通用替代路径） |
| `BattleStage` | 战斗场景表现：消费 StepEvent 流→动画/镜头/飘字/音效/菜单轮询；镜头策略（field 跟随 ↔ battle 固定，用引擎 Camera priority 切换） |
| `FieldStage` | 探索表现：GridMover/CharacterController 移动、明雷 AI、交互物、暗雷计步上报 encounter |
| `DialogueUI / MenuUI` | 对话打字机（引擎 TextRenderer 逐字可见数）+ 战斗菜单/物品/商店/队伍四套数据驱动 UI 骨架（gs::gui 拼装） |
| `ActionRecipe` | 动作配方系统：`name → 轨道[{属性,时长,曲线,关键帧}]`，无骨骼动画时的通用表现方案（定位为数据驱动的轻量补间，明确不膨胀成动画系统）；引擎骨骼动画落地后可共存 |
| `AssetBinder` 配置 | 项目资源清单 + 回填报告接入引擎 `BindSceneResources` |

### F3 · 数据层 schema（框架定义的十类通用表）

`units / skills / damage_params / status / items / equipment / growth / encounters+drops / dialogues+quests / shops`

- 每类表 = JSON，由框架 `TableLoader` 装载（schema 版本号字段 + 必填/枚举白名单校验 + 未使用键反查防拼错）——**校验与装载逻辑在框架，引擎只提供通用 JSON 解析接口**；
- **异度装甲的 8 张 Excel 模板就是这套 schema 的第一个实例**——字段模板直接映射，缺的（对话/任务表）补上；
- schema 只定字段与类型，不锁数值语义——复刻项目导入原版口径数值，新 IP 项目自定，框架无感；
- 对引擎的移交诉求：现 `framework/data/DataTable` 的表结构假设（`{version, rows[{id,…}]}` 约定、校验规则）迁入框架 TableLoader；引擎保留 `JsonValue` 级通用解析/读取接口。存档同理：`SaveGame` 的 3 槽管理与原子落盘可保留为无结构文件工具，`{version, savedAt, payload}` 语义与迁移机制移交框架。

---

## 四、核心契约（接口草图，定形不定量）

```cpp
// battlecore：逻辑→表现的唯一通道（纯数据，可序列化 = 可录像回放）
struct StepEvent {  // e.g. ActionBegin/AnimCue/DamageNumber/StatusApply/Death/PhaseChange/BattleEnd
  double at; std::string kind; nlohmann::json args; };

class ITurnResolver { public:
  virtual void BeginRound(BattleState&, Rng&) = 0;
  virtual bool NextAction(BattleState&, ActionTicket& out) = 0; };  // ATBGauge/SpeedOrder/...

class IDamageStage { public:  // 有序组成 DamagePipeline，参数来自 damage_params 表
  virtual void Apply(DamageCtx&, const StageParams&) = 0; };

// 存档协议：结构由框架定义，每个 system 一节，SaveManager 装配整档 + 版本迁移链
class ISaveFragment { public:
  virtual std::string Section() const = 0;
  virtual void Save(nlohmann::json&) const = 0;
  virtual void Restore(const nlohmann::json&, int fromVer) = 0; };

// 事件解释器：世界能力反向注入，systems 无头可测
class IEventWorld { public:
  virtual void Say(...); virtual void GiveItem(...); virtual void StartBattle(...);
  virtual void ChangeScene(...); virtual void PlayBgm(...); /* …op 对应 */ };
```

**无头测试工程**（`tests/`，独立编译目标）：加载真数据表 + 无 I/O 的 FakeWorld，跑战斗模拟/任务流程/存档往返。这是「逻辑先行」的验收工具，也是每个里程碑回归基线的载体（异度 M1 的无头模拟器就是它的第一个应用）。

---

## 五、项目目录规范（框架版工程模板）

```
D:/games/<项目>/
├── project.json / <项目>.slnx / .vcxproj        ← 引擎 SDK 锁版本机制原样保留
├── src/ core/ systems/ game/ tools/ main.cpp    ← main 只组装 JRPGRuntime
├── tests/                                        ← 无头测试工程（新增长项）
├── assets/{data, scenes, textures, fonts}/
└── .editor/                                      ← 编辑器状态（引擎机制）
```

对引擎的两项诉求（均为引擎自身演进议题，框架不代做）：
1. **工具链**：create_project 提供「JRPG 模板」变体，建项目时自动铺好上述骨架（阶段2 再做，现阶段手动整理即可，不阻塞）；
2. **结构移交**：`DataTable` 的表结构约定与校验、`SaveGame` 的 payload 语义与迁移机制移交框架接管；引擎侧保留通用 JSON 解析接口与无结构的文件 IO 工具。移交完成前，框架 TableLoader/SaveManager 先行实现，不等引擎。

---

## 六、双项目兼容论证（通用性检验）

| 框架决策 | 异度装甲（复刻+现代化，逻辑先行） | 未来新 IP JRPG |
|---|---|---|
| TurnResolver 策略位 | 挂 `ATBGauge`（条满停表/改全即时 = 换策略或改参数，M0 决策点被架构消化） | 挂 `SpeedOrder` 或其他，甚至两种战斗并存 |
| DamagePipeline 阶段注册 | 逐字挂原版三层公式（Hit/Reduction/LinearDamage），社区公式先行、真值校准后替换阶段参数 | 自定义阶段顺序与参数 |
| 数据 schema 不锁数值 | 导入原版真值/社区口径（`*.json` 原样迁移、只增不减） | 自研数值 |
| 习得=门槛集求值 | 等级+熟练度双门槛配置 | 技能树/金币购买等任意门槛组合 |
| systems 无头 + tests 目标 | M1 灰盒期无美术跑通并出 7 条验证线报告 | 同样吃这套回归基线 |
| EventRunner op 注入 | 章节任务链、原版 mapvars 式 flag | 主线支线任意结构 |
| 机甲不做=不注册 | 不实现该单位形态/不填对应表行，框架无感 | 载具/变身系统作为项目层扩展注册 |
| 灰盒→成品两阶段 | 占位几何体跑通全流程→后期美术替换，表现层可换壳（框架的 StepEvent 契约保证换壳不伤逻辑） | 直接成品管线 |

结论：两类项目的差异全部落在「注册什么策略、填什么数据」，框架骨架无感。**唯一需要警惕的泄漏**：异度的复刻工具（FAT 提取、逐拍对照表、原版数据转换器）属于项目 `tools/`，禁止进框架。

---

## 七、框架建设节奏（映射异度装甲里程碑）

框架不独立排期，随异度工程生长，但每阶段遵守「先按三个项目想，只写这一个」的纪律：

| 里程碑 | 框架侧产出 | 沉淀检验 |
|---|---|---|
| M0 | 目录规范落地、F0 全套骨架、十类 schema 初稿、无头测试工程 | core 编译目标零引擎渲染 include |
| M1 | battlecore（三策略位首挂 ATBGauge+原版公式阶段+FSM AI）、EventBus/Rng 实战、无头模拟器 | 战斗模块删掉 game/ 仍可编译运行 |
| M2 | RenderOrchestrator、BattleStage、ActionRecipe、DialogueUI 打字机 | 逻辑重跑 M1 对照零漂移 = 分离纪律生效 |
| M3 | progression、SaveManager 全形态（迁移链跑通一次 v1→v2 演练） | 存档往返 + 版本迁移测试绿 |
| M4 | event（op 集扩到 ~20）、quest、DialogueUI 全量 | 第一章任务在无头 tests 里跑通一遍 |
| M5 | FieldStage、菜单四套 UI 骨架 | —— |
| M6 | economy 校验工具、平衡报表 | 框架 v0.9 冻结，等第二个项目验收升 v1.0 |

---

## 八、明确不做（边界）

- 不做脚本 VM / 热重载（引擎 P2 议题，框架不越位）；
- 不做编辑器内表格/对话/任务定制面板（编辑器二进制不含框架组件，用「JSON + 校验工具」工作流闭环；框架不反向进入引擎编辑器）；
- 不做多存档格式的向前万能兼容（只做显式迁移链）；
- 不把「异度现代化决策」（停表去留等）写死进框架——它们是策略注册与表参数；
- 不做对象池/Job 系统/引用计数（引擎 Backlog 域，框架不代打地基）。

## 九、风险登记

| 风险 | 等级 | 缓解 |
|---|---|---|
| 框架被异度特例污染，第二个项目不可用 | 高 | systems 零项目词汇评审规则；tests 编译目标物理验证；复刻工具全进项目 `tools/` |
| 无热重载拖慢玩法迭代（C++ 全重编） | 中 | 数据全表 JSON 外置热改；逻辑迭代集中在 battlecore 稳定后自然减速；脚本层留给引擎 P2 |
| 薄层（RenderOrchestrator 等）引擎落地后没人回退 | 中 | 每处薄层文件头标注回退条件；引擎 T1/T2 验收单里列入「替换框架薄层」 |
| DataTable/SaveGame 移交期双实现漂移（引擎旧件仍被误用） | 中 | 框架 TableLoader/SaveManager 为唯一入口，项目禁用引擎旧接口（评审规则）；引擎侧移除/降级为内部件后自然收口 |
| 编辑器无法编辑框架自定义组件 | 低 | 玩法数据本就不进 scene，schema 表 + JSON 工作流闭环；编辑器扩展不在框架职责内 |
