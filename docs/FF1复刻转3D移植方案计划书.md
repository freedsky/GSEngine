# FF1 复刻转 3D 移植方案计划书

> 版本：v1.1（2026-12-22，审查后修订）
> 输入前提：
> - 旧工程 `D:\EngineProject\EVAEngine`（FF1 复刻，2D 像素，M7.0 封版，686 用例通过）
> - 新引擎 `D:\GSEngine`（已具备 3D 底座 + 模型导入，SDK 隔离 M0-M4 已落地）
> - 美术管线 `D:\ArtLineWork`（2D: ComfyUI/SD1.5 文生图；3D: 文字 → Three.js 几何体拼装 → GLB）
> - 已定边界（2026-12-22 拍板）：**只做模型导入**；不做材质/光照系统、不做骨骼蒙皮、不做粒子；动画全部程序化生成。

---

## 0. 审查结论（2026-12-22，v1.1 修订）

**总评：通过，可推进。** 架构分层（systems 零 FF1 词汇 / game 内容层 / 场景栈战斗 / 2D 投影特效绕开 alpha 缺口）与项目既有约定一致，阶段划分可执行。审查实测发现原 v1.0 的"现状快照"已过时，以下条目已按实测校正：

| 原条目 | 实测结论 | 处理 |
|---|---|---|
| §2.1 "cgltf 当前未跟踪" | **已被 git 跟踪**（`git ls-files` 确认） | 撤销 |
| §2.1 "registry 仍只有 607fd9e" | **已有 3 快照**：607fd9e / 9cedb35 / **4d8fe51**（最新，含模型能力） | 撤销阻塞 |
| §4 P0 "提交模型导入全部文件" | 已在 commit `9cedb35` 提交 | 标记已完成 |
| §7 R10 "编辑器 M4 `--project=` 未做" | **已实现**（`editor/core/ProjectMode.h`） | 撤销该风险 |
| §2.3 "events 在 `events/*.json`" | 实际在 `assets/data/events/{town,forest,dungeon}.json`（3 份） | 路径校正 |

**开工闸口（P0 残留 1 项）**：快照 `4d8fe51` 的 `dirty:true`——注册表最新两条快照均在脏工作区发布（本次审查时工作区有大量 `log/shots_m8x/*.png` 删除未提交）。SDK 内容完整，但为满足 M-P0 "git 干净"判据，需在提交/清理后重发一次 `dirty:false` 的干净快照。其余 P0 项已满足。

**审查新增风险**：
- **R11**：P1.3 "同种子伤害序列与旧工程一致"依赖旧工程可编译出基准。旧工程 `build_check/AllTests.exe` 存在但需确认可运行且 686 用例口径可复现——若无干净基准，退化为"双实现并跑对拍 + 关键样例手工断言"。
- **R12**：P1.1 "只用 SDK 公开头"要求 `battlecore/event` 直迁时不能依赖引擎内部头；旧 `framework/*` 与 GSEngine SDK framework 同名但实现不同，须逐类型核对而非按名套用。

---

## 1. 目标与范围

### 1.1 目标
把 FF1 复刻（探索 + 回合制战斗 + 成长/装备/商店/存档/事件剧情）完整移植到新引擎的游戏工程中，视觉从 2D 像素转为 **lowpoly 3D**，UI 转为**动漫中世纪风 2D 屏幕空间 UI**。

### 1.2 范围内（In）
- 3 张地图（town 20×15 / forest 40×24 / dungeon 30×30）的 3D 化重建；
- 回合制战斗完整移植（逻辑 100% 继承旧步骤队列架构），表现层重写为 3D 沙盘式；
- 4 职业角色、6 敌人、若干 NPC、场景 props 的 lowpoly 资产生产与接入；
- 动漫中世纪风 UI 全套生产与接入；
- 全部 JSON 数据表 / 事件脚本 / 音频原样迁移。

### 1.3 范围外（Out，本期明确不做）
- 引擎材质系统、光照/阴影系统、骨骼蒙皮动画、粒子系统；
- 大地图/overworld（旧工程本来就没有，不加需求）；
- 手柄支持、OGG 音频、3D 物理驱动的玩法（沿用旧逻辑格碰撞）；
- NPC 巡逻/AI 移动（旧工程 NPC 即静态站立，保持一致）。

---

## 2. 现状核查结论

### 2.1 引擎模型导入（2026-12-22 核查）

| 项 | 状态 | 证据 |
|---|---|---|
| GLB/glTF/OBJ 解析 | ✅ 可用 | `src/assets/loaders/{GltfModelLoader,ObjModelLoader}.cpp`，cgltf 单头实现 |
| 顶点格式 | ✅ 无需扩展 | 仍 pos/normal/uv 32B（`Mesh.h:28`），与 lowpoly 无骨骼无 PBR 的资产形态匹配 |
| 法线处理 | ✅ 已解决 | `ModelData.h:21` Auto/Calculate/None + 60° 平滑角，非索引自动转 |
| 接入链 | ✅ 闭环 | `MeshRenderer.modelPath` → 序列化 → 编辑器属性/拾取（`PropertyRegistry.cpp:136`、`ScenePicking.h`） |
| 演示与验收 | ✅ 有 | `assets/scenes/demo_models.scene` + cube.glb/crate.obj，GL↔VK 走查记录 |
| 节点层级 | ⚠️ 展平 | 世界矩阵烘焙为子网格，不保留父子树——对单物体 props 无影响（3D 管线模板本就要求 single grouped object） |
| alpha 混合 | ❌ 无 | `mesh.frag` 仅 `u_Tint`，`Renderer3D.h:47` 不透明绘制 → 淡出/世界空间透明特效做不了，**方案见 §5.4 替代路径** |
| 模型热重载 | ❌ 无 | 仅 `ModelCache::Clear()`，迭代美术资产时重启/清缓存，见 §7 风险 R7 |

**硬前置（v1.1 修订：前 3 项已实测完成，仅剩第 4 项 dirty 重发）：**
1. ~~`git add` 全部模型导入相关文件（含 cgltf）——已提交于 `9cedb35`，`git ls-files` 确认已跟踪~~ ✅
2. ~~cgltf MIT 许可证纳入归档清单~~ ✅（随 `9cedb35` 发布）
3. ~~`tools/export_sdk.ps1` 发布新快照~~ ✅（registry 已有 3 快照，最新 `4d8fe51` 含模型能力）
4. **待办**：在干净工作区重发 `dirty:false` 快照；并在隔离工程验证 SDK 能加载 glb（MyGame 现为已有工程，可复用做隔离验证）。

> 白名单结论：cgltf 只在 .cpp 展开、公开头零泄漏，`sdk_pack.py` 白名单**不需要**加 cgltf（已复核 `THIRD_PARTY_EXPORT` 清单）。

### 2.2 引擎能力对照（FF1-3D 视角）

| 能力 | 状态 | 对移植的意义 |
|---|---|---|
| 透视相机 + Camera.priority/FindActive | ✅ | field 跟随相机 ↔ battle 固定相机，切换零引擎改动 |
| SceneManager 场景栈 + 淡入淡出 | ✅ | battle 用压栈场景实现（优于旧工程的同层 flag 方案，见 §3.4） |
| ECS + SceneSerializer(JSON) + 编辑器 | ✅ | 3D 场景数据驱动可编辑 |
| 合批 M11（键 = mesh+texture） | ✅ | 地面瓦片/重复 props 免费受益 |
| framework/ui + gui（九宫格/BMFont/打字机） | ✅ | 动漫中世纪 UI 直接可挂 |
| framework/save（3 槽 + 版本迁移） | ✅ | 存档体系直接复用 |
| framework/tilemap / grid / data / physics | ✅ | GridMover 逻辑格移动可直接沿用；Jolt 本期不用 |
| framework/battle、framework/event | ❌ 不在引擎 | **下沉到游戏工程 systems 层**（README:26 亦明确 event 属内容层） |
| 音频仅 WAV | ⚠️ | 旧资产全 WAV，兼容；37.5MB 无授权曲必须清理 |

### 2.3 旧工程资源盘点（转 3D 处理矩阵）

| 类别 | 存放位置（旧） | 数量级 | 处理 |
|---|---|---|---|
| 数值/剧情数据表 | `assets/data/*.json`（actors/enemies/spells/items/encounters/input/audio）+ `assets/data/events/*.json`（town/forest/dungeon，实测路径） | 7+3 份 | **原样迁移** |
| 地图源数据 | `assets/maps/*.tmj`（4 层） | 3 份 | 保留作布局蓝本，**设计期转换**为 3D scene（§4 P2） |
| 角色/NPC/敌人精灵 | `assets/textures/{hero_walk,npc,enemies}.png`、`atlases/` | 3 张图集 | **替换** → 4 职业 + 6 敌人 + NPC lowpoly GLB |
| tileset | `assets/textures/tileset_placeholder.png` | 1 张 | **替换** → 地面/墙/props 模块 GLB |
| 战斗背景 | 无（纯色） | 0 | **新建** → 3D 竞技场拼件（§5.2） |
| UI 图集/字体 | `assets/textures/ui_atlas.png`、`assets/fonts/` | 1 图集 + BMFont×2 | **保留 2D 屏幕空间**，图集重做为动漫中世纪风；yahei16 有授权风险需换 OFL 字体（§7 R5） |
| 音频 | `assets/audio/` | 5 BGM + 11 SFX | **保留**（清理无授权曲） |
| 存档 | `assets/saves/` | 3 槽 | 迁移到 `%APPDATA%\FF1-3D\saves`，沿用版本迁移 |
| 死资源 | `assets/textures/role/` 等 | ~18MB | 不迁移，直接丢弃 |

---

## 3. 总体架构设计

### 3.1 工程位置与目录结构

游戏工程用 `tools/create_project.ps1` 创建为 `D:\games\FF1-3D\`，`project.json` 记录 `gs-sdk://<新commit7>`。

```
D:\games\FF1-3D\
├── project.json
├── src\
│   ├── main.cpp                  # 模板入口（Application 组装）
│   ├── physics\GamePhysics.*     # 模板自带门面（本期基本闲置，保留）
│   ├── systems\                  # ★ 通用系统层：零 FF1 词汇，禁止 include game/ 任何头
│   │   ├── battlecore\           #   旧 framework/battle 迁移：状态机/步骤队列/RNG/回合规划
│   │   ├── event\                #   旧 framework/event 迁移：EventRunner + 19 op/7 条件 + IEventWorld/IEventHost 接口注入
│   │   └── gridchar\             #   3D 网格角色移动（基于旧 GridMover + Transform 补间 + 程序化浮动）
│   ├── game\                     # ★ FF1 内容层（与原工程 src/game 目录名一一对应）
│   │   ├── field\                #   FieldScene, PlayerController, InteractionProbe, ContentTables
│   │   ├── battle\               #   BattleScene3D, ActionRecipes(动作配方), FxOverlay(2D投影特效), 战斗UI绑定
│   │   ├── party\ level\ item\   #   入队/升级/装备道具（旧逻辑近乎纯数据，直迁）
│   │   ├── save\                 #   GameSave 接线 + %APPDATA% 路径
│   │   └── ui\                   #   UIDialogue/UIStatus/UIEquip/UIItem/UIMenu/战斗面板 → 基于 framework/gui 重建
│   └── platform\                 #   （如需）平台细节，对齐旧工程同名层
├── tools\
│   └── tmj_to_scene.py           # 设计期地图转换脚本（不进运行时）
└── assets\
    ├── data\                     # JSON 数据表 + events（原样迁移，只加字段不删）
    ├── maps\                     # .tmj 源文件（仅设计期读取）
    ├── build\scenes\             # 转换产物 + 手工调校后的 3D scene JSON（运行时读这里）
    ├── models\ff1\
    │   ├── chars\   enemies\   npcs\   props\   tiles\
    ├── textures\  atlases\  fonts\  audio\
    └── ui\                       # 动漫中世纪 UI 图集（九宫格区域定义文件随附）
```

### 3.2 分层与依赖规则（与原工程一致性）

原工程依赖链 `core → platform → render/assets → foundation → app → framework → game`，只向下、framework 零反向依赖 game。移植后：

```
GSEngine SDK（引擎层，原 core..framework 全部）
        ▲ 仅通过 SDK 公开头 + GamePhysics 门面
        │
game\（FF1 内容） → systems\（通用战斗/事件/移动系统）
```

三条硬规则，保证高扩展低耦合：
1. **单向依赖**：`systems` 不得 include `game` 的任何头；`game` 只 include `systems` 与 SDK 公开头。沿用旧工程已验证的接口注入模式（`IEventWorld`/`IEventHost`），battlecore 对外只暴露"状态机 + 步骤队列事件回调"。
2. **表现与逻辑分离**：battlecore 纯数值/时序，不碰渲染器类型；渲染、动作配方、飘字全在 `game/battle`。旧工程这套分离是现成的（伤害在回合规划期算好、同种子可复现），必须保留——它同时是本项目的回归测试基准。
3. **升级通道**：将来若第二游戏需要 battlecore/event，整目录上提进引擎 framework 即可（因为零 FF1 词汇 + 已接口化）；反向不允许——任何 FF1 专属逻辑不得写进 systems。

### 3.3 旧 → 新代码映射表

| 旧文件（EVAEngine） | 新位置（FF1-3D） | 迁移方式 |
|---|---|---|
| `framework/battle/{BattleStateMachine,BattleAction,...}` | `src/systems/battlecore/` | 直迁；剥掉 `IRenderer2D` 相关残留，演出数据改为通用"步骤事件"回调 |
| `framework/event/{EventRunner,...}` | `src/systems/event/` | 直迁（接口注入设计原样保留） |
| `framework/grid/GridMover` | 逻辑并入 `src/systems/gridchar/`（SDK 里 framework/grid 亦可复用） | 16px 网格 → 世界单位网格（比例常量见 §4 P2） |
| `game/battle/BattleSession.cpp` | `src/game/battle/BattleScene3D.cpp` | **重写表现，保留流程**：StartBattle 参数、FinishBattle 回写、Wipe 分支语义逐函数对照 |
| `game/field/FieldLayer.cpp`（3318 行中心） | `src/game/field/FieldScene.cpp` | 拆分迁移：地图加载 / portal / 遭遇触发 / 事件挂点 分文件，避免再出一个 3000 行巨类 |
| `game/field/{PlayerController,InteractionProbe,ContentTables}` | `src/game/field/` 同名 | 直迁 + 坐标换算 |
| `game/{party/PartyJoin, level/LevelUp, item/EquipItem, item/ItemUse, save/GameSave}` | `src/game/` 同名目录 | 直迁（纯数据逻辑） |
| `framework/ui + game/ui/UI*`（6 个游戏菜单） | `src/game/ui/` | 基于 SDK `framework/gui`（ECS 版，锚点布局/UIButton/UIScrollRect）重建；旧 UITheme 九宫格区域定义换皮 |
| `assets/data/*.json`、`events/*.json` | `assets/data/` | 原样复制，**只增不减**（新增 `model` 字段等） |
| `tools/TiledJsonLoader.cpp`（404 行解析逻辑） | `tools/tmj_to_scene.py` 参考蓝本 | 移植成 Python 设计期脚本，运行时不依赖 tilemap 解析 |

### 3.4 场景与相机架构

| 场景 | 相机 | 渲染内容 | UI |
|---|---|---|---|
| FieldScene（每张地图一实例或热切换） | 第三人称微俯跟随，`priority=10` | 地面瓦片、props、角色、NPC（MeshRenderer + 程序化移动） | HUD（小地图本期不做）、对话框（2D 遍） |
| BattleScene（SceneManager **压栈**） | 固定机位微俯（对称构图），`priority=20` | 竞技场拼件 + 敌人一排 + billboard 位 | 指令面板、队伍面板、飘字（2D 遍） |
| 转场 | — | SceneManager fade 0.3s 替代旧的同层 flag 早退 | — |

> 改进说明：旧工程"同层内 m_Battle != nullptr 即战斗"耦合了 Field 渲染早退；新工程用场景栈，Field 保留在栈底（战斗不可存档的旧约束天然保持——战斗场景不进 SaveGame）。

### 3.5 数据与资产流

```
数值流：assets/data/*.json ──(DataTable, 不动)──> battlecore / game 逻辑
布局流：*.tmj ──tmj_to_scene.py──> build/scenes/*.scene ──(编辑器人工微调)──> 运行时
模型流：ArtLineWork 队列 ──GLB──> assets/models/ff1/** ──(数据表 model 字段引用)──> ModelCache
表现流：动作配方表(代码内 JSON 常量) ←─ PlayAnim(name) ←─ battlecore 步骤队列
```

---

## 4. 阶段计划

### P0 · 引擎收尾与 SDK 发版（v1.1：0.1–0.3 已完成，仅剩 0.4）

| # | 任务 | 状态 / 注意点 |
|---|---|---|
| 0.1 | 提交模型导入全部文件（**含 cgltf 头文件**） | ✅ 已完成（commit `9cedb35`） |
| 0.2 | cgltf MIT 许可证加入第三方许可证清单 | ✅ 已随提交发布 |
| 0.3 | `export_sdk.ps1` 发布新快照 | ✅ 已发布（registry 3 条，最新 `4d8fe51`）；**残留**：当前最新快照 `dirty:true`，需干净工作区重发一次 |
| 0.4 | 干净环境验证：MyGame 隐藏引擎 `src/third_party/x64` 后编译 + 加载 cube.glb | **待办**；隔离证明重演（同 M2 验收做法），防止"本地能跑、SDK 缺件" |

**验收**：新快照在独立工程内完成 OBJ+GLB 各一模型上屏（编辑器或运行），git 工作区干净（当前脏在 `log/shots_m8x/*.png` 删除未提交）。

### P1 · 游戏工程骨架 + 逻辑层迁移（无美术，全 Box/Plane 占位）

| # | 任务 | 注意点 |
|---|---|---|
| 1.1 | `create_project.ps1` 建 FF1-3D，`#include` 冒烟 | 只用 SDK 公开头；发现缺哪个头先记清单，**不许改引擎路径绕过**，统一攒到下次发版 |
| 1.2 | 迁移 `assets/data` 7 表 + events 3 份 + audio（剔无授权曲）+ fonts | 路径基准与 SDK assets 装载约定对齐；saves 改 `%APPDATA%\FF1-3D\saves` |
| 1.3 | 直迁 systems/battlecore + systems/event | battlecore 剥离渲染依赖后先写"无头冒烟"：同种子跑一场完整战斗，断言伤害序列与旧工程一致——这是旧 686 用例精神的最小回归 |
| 1.4 | game 层 party/level/item 直迁 | 基本零改动，注意旧代码里 320×240 虚拟分辨率硬编码常量全部外提为配置 |
| 1.5 | FieldScene 用 Box/Plane 占位搭 3 张图（先手写 scene 或粗转换脚本） | 只为跑通：portal 切图、遭遇率触发、NPC 交互、事件 say/choice/give_item |
| 1.6 | BattleScene3D 用 Box 敌人跑通全流程 | 四指令（攻击/魔法/道具/逃跑）+ Wipe 分支 + FinishBattle 回写；布局用旧公式换算（§5.2） |
| 1.7 | 存档闭环：存 3 槽 / 读 / 版本迁移字段核对 | 战斗中新档不可存的旧约束保留 |

**验收**：占位画质下全流程"村庄→森林→迷宫→战斗→升级换装→存档→通关循环"可玩。
**架构检查点**：grep 确认 systems/ 无 `#include "game/`；无 FF1 名词（slime/goblin/职业名）出现在 systems/。

### P2 · 地图 3D 化转换 + 相机/移动

| # | 任务 | 注意点 |
|---|---|---|
| 2.1 | 写 `tools/tmj_to_scene.py`（参考旧 TiledJsonLoader 404 行） | 输入 .tmj + 映射表 `tile_props.json`（tile 索引 → 模型路径/缩放/旋转变体），输出 `build/scenes/*.scene`；**设计期工具，运行时零依赖** |
| 2.2 | 网格单位统一 | 比例常量 `TILE_SIZE`（建议 1 世界单位=旧 16px）集中一处定义，角色速度/相机高度/布局公式全部由它推导，禁散落魔数 |
| 2.3 | ground 层 → 瓦片实例（同模型同贴图，吃 M11 合批）；decor 层 → props 实体；objects 层 → NPC/宝箱/门（id 透传事件系统） | 转换脚本要**幂等可重跑**：脚本产物区与编辑器手工调校区分离（约定：脚本只重写带 `auto:true` 标记的实体，其余保留） |
| 2.4 | collision 层 → 可通行 bool 网格（game/field 逻辑碰撞） | **不要接 Jolt**——FF1 是格行走，旧逻辑最稳；Jolt 只留给可选的 props 演出 |
| 2.5 | systems/gridchar：格间补间 0.15s（旧手感参数）+ 移动时程序化上下浮动 + 8 向 yaw 插值 | 撞墙反馈保留旧行为（SFX + 短后退）；转身用 yaw lerp 0.08s，避免橡皮筋 |
| 2.6 | Field 跟随相机 + Battle 固定相机，priority 切换 | 相机高度/俯角做成数据（scene 里可调），别写死——这是后期观感迭代最频繁的旋钮 |

**验收**：3 张图 3D 走通，瓦片/props 为真实 lowpoly 或占位 Box 均可，但**相机切换、格移动手感、碰撞、事件触发**与旧版逐项对照不劣化。

### P3 · 战斗 3D 表现（本方案核心，详见 §5）

| # | 任务 | 注意点 |
|---|---|---|
| 3.1 | ActionRecipes 动作配方系统（game/battle 内，约 150 行） | 数据结构：`name → 轨道列表[ {属性(pos/scale/tint), 时长, 曲线, 关键帧} ]`；曲线求值器只支持 linear/ease 即可，不要膨胀成动画系统 |
| 3.2 | 步骤队列绑定：MoveTo/PlayAnim/MoveBack → 配方播放 | **时序常量沿用旧值**（0.18/0.16/0.45/0.22s），手感回归基准；ApplyDamage 仍是唯一改数值点，表现层只消费事件 |
| 3.3 | FxOverlay：伤害飘字/法术序列帧 = 世界锚点投影 2D 遍绘制 | 需 `Camera3D::WorldToScreen`——若引擎没有该函数，用 view*proj 自行换算（glm 在白名单内），**这属于 game 层数学，不向引擎提需求** |
| 3.4 | 假接触阴影：深色圆盘 mesh 钉在角色脚下贴地 | 圆盘比脚大 15%~30%，洞窟场景可整体压低 tint 做氛围（代替光照） |
| 3.5 | 相机演出：受击微震（相机位置偏移正弦衰减）、终结技短推镜 | 震屏改相机偏移量，别直接写 transform 累积误差；用现成 Shake 数据接口思路补旧工程"Shake 只打日志"的坑 |
| 3.6 | 敌人 6 模型 + 阵亡演出（压扁+下沉+可选 tint 变暗） | 无 alpha 混合，淡出走"压扁沉入地面"，地面竞技场要够大避免沉底穿帮 |

**验收**：同种子战斗画面与旧版逐拍对照表（谁打谁、何时飘字）时序一致；截图评审 lowpoly 沙盘观感。

### P4 · 美术批量生产与替换、整体打磨

| # | 任务 | 注意点 |
|---|---|---|
| 4.1 | UI 先行：`ui_*` 2D 任务 5~8 张风格基准 → 审查画廊定稿 → 批量铺全（面板/框/按钮/光标/道具图标 40±） | 图标 64×64 transparent:true；面板 nine_slice_margin:16；全套复用同一组风格词保证统一；管线只出图不出布局，布局在 framework/gui 里做 |
| 4.2 | 三视图：每资产 3 任务（front/side/back），**同 seed + 同正文 + 只换视角短语**，一批投 pending | SD1.5 排三栏不可靠（arch_shrine_001 实测），坚持分三次单视角；`transparent:false` 防浅色误抠；加 `character reference sheet, T-pose, no perspective, plain white background` |
| 4.3 | 几何体清单式 3D 描述：人眼看三视图 → 逐部件写基础几何体构成 + 逐颜色点名 | 保留模板硬约束：`low poly, 500-1500 triangles, single grouped object, centered at origin, no ground/sky/text`；面数校验 200–20000 之间留余量 |
| 4.4 | GLB 入库替换占位（`assets/models/ff1/**` + 数据表 `model` 字段回填） | 无模型热重载：换模后清缓存/重启编辑器，排期按"一批一次重启"组织，别按小时迭代 |
| 4.5 | 打磨轮：战斗背景竞技场三套皮（草地/森林/洞窟）、NPC 假影、BGM 换曲点核对、字体替换落地 | 用 feedback.txt + requeue.py 回流不达标资产 |

**验收**：全资产替换完成 + UI 换皮完成后的完整流程试玩包；对照 §8 总验收表逐项打勾。

---

## 5. 战斗表现详细设计（3D 沙盘式）

### 5.1 设计立场
FF1 原作的战斗本质是"平面仪式化陈列"：敌人一排面向玩家、菜单在下方/侧边、演出靠闪烁和位移。**lowpoly 静物 + 程序化动作 + 2D 投影特效**恰好是这一形态的三维化直译，且完全避开引擎缺口（无蒙皮、无粒子、无光照、无 alpha 混合）。

### 5.2 竞技场布局换算
旧 320×240 虚拟屏 → 世界单位（TILE_SIZE=1，旧 16px=1 单位）：

- 敌人位：旧 `x=160+(i-(n-1)/2)*92, y=76` → 世界 `z=-2.0`（相机前 2 单位），`x=(i-(n-1)/2)*5.75`，间距按模型 AABB 自适应压缩 15%；
- 相机：高 ≈4.5 单位、俯角 ≈18°、看向敌人排中心——保证敌人一排完整入画且带轻微纵深；
- 竞技场地面：3~5 块地面拼件 + 一圈低矮边界 props（岩壁/树墙/石砖沿），每套图一种皮。

### 5.3 动作配方表（首批）

| 配方名 | 触发 | 轨道内容 |
|---|---|---|
| `idle_bob` | 循环 | y = A·sin(2πt/T)，A=0.03，T=2s；缩放 ±1% 呼吸 |
| `attack_lunge` | 我方指令攻击 | 0~0.18s 弧线冲至敌前（位置 Bezier 近似 = 线性 x + y 抛物抬升 0.3）→ 命中帧 tint 脉冲 → 0.18s 回位 |
| `hurt_flash` | 受击 | tint：白 0.08s → 红 0.08s → 白 0.08s → 原色；缩放 1.0→0.92→1.0（0.1s） |
| `cast_pump` | 施法（保留旧咏唱 0.22s） | y 两次小幅跳 + 按学派 tint 偏色（白魔偏金、黑魔偏紫） |
| `death_sink` | 阵亡 | scale.y 1→0.15（0.4s）+ pos.y 下沉半个身位 + tint 变暗 |
| `win_pose` | 胜利 | 全队轻微上浮 + 微缩放脉冲一次 |

我方**不建模**（沿用旧设计，右侧队伍面板代替），二期若想提升再加"越肩两角色后脑勺"静态模型，纯装饰零成本。

### 5.4 特效与飘字（零 alpha 方案）
- 伤害数字/MISS：FxOverlay 在敌人头顶世界锚点 → `WorldToScreen` → 2D 遍 BMFont 绘制 + 上飘 0.45s 补间（与旧时序一致），字号随投影距离缩放；
- 法术演出帧：2D 管线生成 4~6 帧序列帧图集（火球/光球/毒雾…`asset_role:sprite`），2D 遍在投影锚点播放——视觉上等同 billboard，但不进 3D 深度通道，**天然规避 alpha 混合缺失**；
- 已知妥协：特效与角色遮挡关系简化为"始终盖在 3D 之上"。对固定机位、敌人一排无前后遮挡的战斗布局，无穿帮风险；若二期做多头 BOSS 纵队再评估引擎透明通道。

### 5.5 与旧时序的对照纪律
实现时维护一张对照表（步骤名/时长/触发时机），每步改动都要能回答"旧版这一拍是什么、新版等价在哪个事件"。**同种子可复现**是 battlecore 的出厂特性，任何表现层改动不得侵入回合规划逻辑。

---

## 6. 美术资产清单（首轮）

| 批次 | 资产 | 数量 | 生产方式 | 备注 |
|---|---|---|---|---|
| UI | 风格基准图 | 6 | 2D 管线 | 定稿风格词后复用 |
| UI | 面板/边框/按钮/光标/图标全套 | ~50 | 2D 管线 | 图标 64²、面板带九宫格边距 |
| 角色 | 4 职业（战/贼/白/黑） | 4×3 视图→4 GLB | 2D 三视图→3D | 每人 ~1200 面目标 |
| 敌人 | slime/goblin/wolf/skeleton/mage/dark_knight | 6 GLB | 同上 | skeleton/mage 复用部分部件 |
| NPC | 村民/店主/旅馆/守卫/剧情角色 | ~8 GLB | 同上 | 允许共享躯干换头部 |
| 场景 | 地面/墙模块 | 3 图 ×2~3 件 | 3D 直接文字 | `tileable look`，靠合批 |
| 场景 | props（树/房屋/宝箱/门/水晶/火把/墓碑…） | ~20 件 | 部分先 2D 概念 | 单件 ≤1500 面 |
| 竞技场 | 战斗地面 3 套皮 + 边界件 | ~9 件 | 3D 直接文字 | 与场景 props 共用词汇库 |

总计 ≈ 95 个 2D 任务 + 45~55 个 3D 任务。按实测 ~200s/3D 资产 + 重试系数 1.5，3D 管线纯机时约 5 小时，瓶颈在人工写清单与审查。

---

## 7. 风险登记册

| # | 风险 | 影响 | 缓解 |
|---|---|---|---|
| R1 | 模型导入未提交/未发快照 | P1 起全部阻塞 | P0 清单 0.1-0.4 作为开工闸口 |
| R2 | SDK 公开面缺件（如 WorldToScreen 需求、TiledJson 相关） | 中途被迫发版，860MB/次 | P1 起维护"引擎需求攒批清单"，按里程碑合并发版 |
| R3 | alpha 缺失导致演出档次受限 | 中 | §5.4 的 2D 投影方案已兜底；确需世界空间透明再立引擎专项 |
| R4 | SD1.5 三视图角色间不一致 / 视角短语失效 | 美术返工 | 同 seed + 固定正文；不合格走 requeue；允许"角色只出正视图直接建模"降级路径 |
| R5 | yahei16 字体商用授权风险；37.5MB 无授权 BGM | 法务 | 换 OFL 中文字体重烘焙（bake_bmfont.py 现成）；无授权曲直接删除不迁移 |
| R6 | FieldLayer 3318 行巨类直迁 | 可维护性 | P1.5 明确拆分迁移，不按原文件整体搬 |
| R7 | 无模型热重载，美术迭代节奏慢 | P4 排期 | 批量替换 + 重启策略；顺手给编辑器提一个"清模型缓存"按钮（游戏层可做则游戏层做） |
| R8 | 合批键仅 (mesh,texture)，props 材质多样性差 | 性能 | 首轮场景件数 <200/屏，风险低；监控 Profiler 数据再定 |
| R9 | 存档兼容：旧档含 sprite 时代字段 | 玩家资产 | 沿用 SaveMigrations 机制加迁移器 v(n+1)，旧档不强制弃用 |
| ~~R10~~ | ~~编辑器 M4 `--project=` 未做~~ | — | **已撤销**：M4 项目模式已实现（`editor/core/ProjectMode.h`，`--project=<项目根>` → GS_ASSETS 指向项目 assets、状态落项目 `.editor/`）。编辑器可直接编辑游戏工程 scene，无需手动同步 |
| R11 | P1.3 同种子回归依赖旧工程可编译出基准（旧 `build_check/AllTests.exe` 存在，686 用例口径待确认可复现） | 回归基准 | 先试跑旧 AllTests.exe 取基准；不可行则退化为"双实现并跑对拍 + 关键样例手工断言" |
| R12 | 旧 `framework/*` 与 GSEngine SDK framework 同名但实现不同，`battlecore/event` 直迁易按名误套 | 迁移返工 | P1.1 冒烟时逐类型核对公开头签名，攒"缺件清单"；不按类名想当然 |

---

## 8. 里程碑总览与验收汇总

### 8.1 执行进度（2026-12-22 实况）

| 阶段 | 状态 | 证据 |
|---|---|---|
| P0 引擎收尾 | 0.1–0.3 已完成；0.4 隔离验证已达成（FF1-3D 仅凭 SDK 公开头加载 GLB+OBJ，实机 PASS）；残留=重发 `dirty:false` 快照 | 运行时日志 `SDK 模型导入隔离冒烟 PASS（glb=1, obj=1）` |
| P1.1 工程骨架 | ✅ 完成 | `D:\games\FF1-3D`，SDK `gs-sdk://4d8fe51`，Debug 编译 0/0 |
| P1.2 资产迁移 | ✅ 完成 | 7 表+3 事件+3 地图+16 音频；剔无授权曲；10 JSON 全合法 |
| P1.3 systems 层 | ✅ 完成 | battlecore+event 12 文件；架构检查 PASS；**同种子对拍逐字节一致** |
| P1.4 game 数据层 | ✅ 完成 | 18 文件；编译 0/0；新旧 SaveGame/DataTable 同源 |
| P1.5 可玩垂直切片 | ✅ 完成 | `FieldScene3D.{h,cpp}` 3D 探索+战斗+存档闭环；自检日志遭遇→胜利→金币回写、存档 777 回读一致；3D 画面截图确认；19 TU 编译 0/0 |
| P1.6 事件桥 + 多地图 | ✅ 完成 | `FieldEventBridge.{h,cpp}` 直迁（4 条 static_assert 对齐锁）+ `ContentTables.h` 3 张占位图（网格/NPC/portal）；EventRunner 驱动 guard 事件 17 条指令；portal 切图 town→forest；2D 对话框/选择框占位 |
| P1.7 完整战斗 + 3 槽存档 | ✅ 完成 | 遇敌表掷骰触发战斗；四指令 + Wipe 分支（金币减半回城）+ 胜利回写（金币+经验）；3 槽存档写读 OK/槽隔离 OK/版本=1；自检 26s 零 WARN/ERROR |
| P2.1 转换脚本 + 映射表 | ✅ 完成 | `tools/tmj_to_scene.py`（469 行）+ `tools/tile_props.json`；3 图生成 363/1413/685 实体，`tag=auto` 幂等重跑、对象/portal/虚空/事件引用四项校验全过 |
| P2.2–2.4 尺度/层映射/碰撞 | ✅ 完成 | 统一 `TILE_SIZE=1.0`；`*.scene` 出 ground/decor/props/wall/NPC/portal 视觉实体，`*.field.json` 出 walkable/spawn/objects/camera.lerp（玩法数据不写进 scene 组件，避免编辑器丢字段）；`encounters.json` 补 dungeon 表 |
| P2.5 运行层 + 格移动手感 | ✅ 完成 | `MapRuntime.{h,cpp}` 装载 scene+field.json；`FieldScene3D` 移除 ASCII 手写地图；0.15s 补间 + 移动浮动 + 8 向 yaw 0.08s 最短弧插值 + 撞墙 SFX/短后退；portal 踩格自动切图；修复 `EnterMap` 悬空 `string_view` |
| P2.6 数据驱动相机 | ✅ 完成 | 跟随相机 offset/俯角/FOV 读自 `camera_field` 实体，lerp 读自 field.json；战斗固定机位；shake 只偏移不累积误差 |
| P3.1–P3.3 配方/绑定/飘字 | ✅ 完成 | `game/battle/ActionRecipes.{h,cpp}`（8 配方 + 脱机自检 PASS）、`BattlePresenter.{h,cpp}`（步骤队列绑定、时序 0.97s/行动与旧模板逐拍吻合）、`FxOverlay.{h,cpp}`（game 层 `WorldToScreen` + 飘字 + 5 帧法术序列帧） |
| P3.4–P3.5 阴影/相机演出 | ✅ 完成 | 程序化 16 边圆盘假接触阴影（比脚大 25%，洞窟压暗）；受击微震（高频正弦×二次衰减、仅偏移不累积）+ 终结短推镜 0.55s + 收尾 hold 0.60s |
| P3.6 敌人模型 + 阵亡 | ✅ 完成 | `tools/gen_enemy_glb.py` 生成 6 敌人 lowpoly GLB（5~12 部件/个），`ModelCache` 装载 6/6；`death_sink` 压扁 scale.y=0.15 + 下沉 -0.18 + tint 0.35；实机截图确认 |
| P3 验收与文档 | ✅ 完成 | `D:\games\FF1-3D\P3_BATTLE_TIMING.md` 时序对照表 + 证据索引；`FF1_SIM` 38s 零 WARN/ERROR；Debug 25 TU 0/0；截图评审俯角 18°→30° 等微调已记录 |
| SDK 使用反馈 | ✅ 已记录 | `D:\games\FF1-3D\SDK_FEEDBACK.md`：SDK 问题清单 + 好用程度 8/10 + 行动建议（§6 P1.6 观察、§7 P2 日志分流/AssetPaths 使用约定、§8 P3 绕开验证与 GLB byteStride 约定） |

> **P1 边界说明**：P1.6–P1.7 交付的是"占位画质下全流程可玩"——3 张 ASCII 占位图 + Box NPC/portal、2D 文字对话框、事件驱动战斗。计划书 §4 P1 验收的"村庄→森林→迷宫→战斗→升级换装→存档→通关"闭环中，**升级换装**的完整 8 菜单 UI 与**通关剧情**属 P4 美术/内容层（换皮 + 全量事件脚本接线），不属 P1 占位阶段。事件脚本三家已全部就位（town/forest/dungeon），可按需继续接线。

### 8.2 里程碑出口条件

| 里程碑 | 出口条件（可观察判据） |
|---|---|
| M-P0 引擎就绪 | ✅ 0.1–0.3 已达成（registry 3 快照，最新 `4d8fe51` 含模型能力）；**残留**：重发 `dirty:false` 干净快照 + 独立工程经 SDK 加载 glb+obj 各 1 上屏 |
| M-P1 逻辑闭环 | 占位画面全流程可玩；同种子战斗伤害序列与旧工程一致；systems/ 零反向依赖 |
| M-P2 世界 3D 化 | ✅ 3 图 3D 走通（362/1412/684 实体）；转换脚本幂等重跑校验全过；相机/移动手感参数全部数据驱动；自检 32s 零 WARN/ERROR；三图实机截图核对 |
| M-P3 战斗 3D 化 | ✅ 配方演出 + 飘字 + 微震齐全；`P3_BATTLE_TIMING.md` 时序对照表逐项通过（0.97s/行动与旧模板吻合）；6 敌人 GLB 全部试装（6/6 装载），阵亡压扁下沉 + 终结推镜截图确认；38s 自检零 WARN/ERROR |
| M-P4 美术成品 | 全部资产替换 + UI 换皮；完整流程试玩包；无 R5 授权项残留 |

**每阶段通用纪律**：动引擎之前先问"游戏层能不能做"（本方案里 §5 全部表现均为游戏层可交付）；动 SDK 之前先攒批；每个里程碑结束做一次"隐藏引擎 src 编译游戏"的隔离自检。

---

## 附录 A：关键参考路径
- 旧战斗流程：`D:\EngineProject\EVAEngine\src\game\battle\BattleSession.cpp`、`src\framework\battle\BattleAction.cpp:11-16`
- 旧步骤队列时序常量：MoveTo 0.18s / PlayAnim 0.16s / EffectText 0.45s / 咏唱 0.22s
- 引擎模型链：`D:\GSEngine\src\assets\loaders\ModelLoader.h:60`、`src\foundation\ModelCache.cpp:42`、`src\framework\MeshRenderer.h:49`
- SDK 发布：`D:\GSEngine\tools\export_sdk.ps1`、`tools\sdk_pack.py:28`（白名单）、`gs-sdk\registry.json`
- 隔离方案原文：`D:\GSEngine\docs\游戏工程隔离方案计划书.md`
- 美术管线：`D:\ArtLineWork\art-pipeline\`（PRODUCTION-MANUAL.md、templates\qwen_3d_prompt.txt、queue\pending 样例）
