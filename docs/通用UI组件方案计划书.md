# GSEngine 通用 UI 组件系统 · 详细方案计划书

> 状态：定稿待实施 ｜ 关联文档：`log/添加通用UI组件.md`（实施时创建，逐轮记录）  
> 目标工程：`GSEngine`（静态库，新增 `src/framework/gui/`）+ `GSEngineEditor`（编辑器集成）  
> 参照系：Unity uGUI（`com.unity.ugui` 手册），取其架构，砍其成熟期复杂度。

* * *

## 1\. 目标与范围

### 1.1 一句话目标

在 ECS 场景里以**组件**形式实现一套锚点布局 + 合批渲染 + 事件路由的通用 UI，  
能在编辑器场景中像 Unity 那样「右键 → UI → Canvas/Button/Text…」创建、Inspector 编辑、存进 `.scene` 文件、播放模式下可交互。

### 1.2 范围边界

**做**：

-   布局：锚点式矩形（`UILayout`）、参考分辨率适配（`UIRoot`）、横纵布局组（`UIStackLayout`）；
-   绘制：纯色/贴图/九宫格（`UIImage`）、文本（`UIText`，BMFont 管线）；
-   交互：点击（`UIButton`）、开关与互斥组（`UIToggle`/`UIToggleGroup`）、滑条（`UISlider`）、滚动容器（`UIScrollRect`）；
-   输入路由：命中测试、hover/press/focus 状态机、UI 吞事件查询；
-   编辑器：创建菜单、Inspector 绘制器、场景视图 rect 选框与播放模式输入、序列化往返。

**不做**（明确排除，防止范围蔓延）：

-   Canvas 三种 Render Mode / World Space UI / 多 Canvas 合批策略；
-   Mask 模板测试、Outline/Shadow、GridLayoutGroup、ContentSizeFitter、Dropdown；
-   sprite swap / animation 式按钮过渡（只做颜色过渡）；
-   与老 `src/framework/ui/`（UIElement 树）的任何共享——**零依赖、零资源共享**，老 UI 不改动。

### 1.3 三条总判断

1.  **UI 即组件，不建第二套体系**：一切类型都是 `Component` 子类，走现成的  
    `Scene::Update → Entity::Update → Component::Update(owner, dt)` 驱动、  
    `SceneSerializer::Register<T>` 序列化、`PropertyRegistry::RegisterDrawer<T>` 编辑链路。  
    不新增 System 调度器、不改 `Entity`/`Component` 基类。
2.  **渲染复用 SpriteBatch，不碰 GPU 层**：UI 元素只产「四边形 + uv + color」提交给  
    `IRenderer2D`（`DrawSprite`/`DrawQuad` + `AllocateOrderRange`），排序、合批、双后端全部白嫖。  
    代价是基础版只支持轴对齐矩形绘制（不支持 UI 旋转），换取零渲染层改动。
3.  **framework 不碰资源**：纹理与字体以「路径 + 非拥有指针」存储（与 `SpriteRenderer.texturePath/texture`  
    同一约定），由宿主（编辑器 / 游戏 Layer）在场景加载后回填。UI 模块可以脱离文件系统进行单测。

* * *

## 2\. 总体架构

### 2.1 代码布局

```
src/framework/gui/                新模块，命名空间 gs::gui（引擎库内，不依赖 imgui/SDL 事件）
├── GuiRect.h                     锚点计算纯函数：anchor+offset → Rect（可单测，无状态）
├── UILayout.h/.cpp               组件 "UILayout"        —— RectTransform 角色
├── UIRoot.h/.cpp                 组件 "UIRoot"         —— Canvas + CanvasScaler 合一
├── UGraphic.h/.cpp               抽象基类（不注册）     —— 产四边形 + 命中矩形
├── UIImage.h/.cpp                组件 "UIImage"
├── UIText.h/.cpp                 组件 "UIText"
├── UIButton.h/.cpp               组件 "UIButton"
├── UIToggle.h/.cpp               组件 "UIToggle" + "UIToggleGroup"
├── UISlider.h/.cpp               组件 "UISlider"
├── UIStackLayout.h/.cpp          组件 "UIStackLayout"  —— 横/纵布局组
├── UIScrollRect.h/.cpp           组件 "UIScrollRect"   —— 视图裁剪 + 拖拽滚动
├── UISystem.h/.cpp               非组件：帧输入快照、命中链、焦点/hover（事件系统角色）
└── GuiRender.h/.cpp              非组件：RenderUI(scene, ctx) 两遍绘制入口

editor/
├── ui/GuiDrawers.h/.cpp          各 UI 组件的 ImGui 绘制器（集中一个文件，不摊到每个面板）
├── ui/HierarchyPanel.cpp         追加「创建 UI」子菜单
├── ui/SceneViewPanel.cpp         追加 UI 绘制遍 + UI 实体选框
└── EditorLayer.cpp               播放模式下 UI 输入接线

assets/
├── fonts/gui/                    新字体原件(.otf) + LICENSE + 离线生成的 .fnt/.png
└── textures/gui/                 默认按钮/面板九宫格图集（新画或用 CC0 素材）



```

依赖方向（只允许向下）：

```
editor/ui ──→ framework/gui ──→ render(IRenderer2D) / foundation(TextRenderer) / core
                    │
                    └─→ framework(Component/Entity/Scene/Transform)



```

`framework/gui` 不认识 imgui、SDL 事件、ResourceManager；`Scene.h/.cpp` 与  
`Entity/Component/Transform` **零改动**（UI 绘制由宿主在 `Scene::Render` 之后调  
`gui::RenderUI`，靠 layer 排序压在场景内容之上，见 4.4）。

### 2.2 核心类型关系

```
Entity(Scene 层级树，Transform 父子) ──┬── UIRoot        仅树根实体挂：参考分辨率/缩放/排序层
                                      ├── UILayout      每个 UI 实体必挂：锚点矩形
                                      ├── UGraphic ◄──── UIImage / UIText（绘制）
                                      ├── UIInteractive ◄── UIButton / UIToggle / UISlider
                                      ├── UIToggleGroup / UIStackLayout / UIScrollRect
                                      └── (普通组件可共存：UI 实体也是实体)



```

约定：

-   **UI 子树识别**以 `UILayout` 组件为准（有 UILayout 的实体参与 UI 布局/绘制/命中），  
    `UIRoot` 只是"这棵 UI 树的渲染与适配参数"持有者。一个场景可以有多个 UIRoot（HUD、对话框各一棵）。
-   组件判兄弟一律 `owner.Get<T>()` 现查，不存指针（遵守 Component 两条铁律）。

### 2.3 一帧时序（宿主视角）

```
宿主 Layer::OnUpdate:
  gui::UISystem::BeginFrame(视口尺寸, 鼠标位置)     ← 宿主从自己的输入系统喂
  Scene::Update(dt)                                 ← 现有流程
      └─ UIRoot::Update     收集本帧布局脏，驱动「自根向下」重算序
         ├─ UILayout::Update   脏时: 解析父rect锚点 → WorldRect → 子树置脏
         ├─ UIStackLayout      脏时: 排布子 UILayout
         └─ 交互组件           读 UISystem 的 hover/press → 状态色/值变化 → 触发回调
  Scene::Render(renderer)                           ← 现有流程（layer 低段）
  gui::RenderUI(scene, {renderer, textRenderer, layer=100})  ← 新增一行调用
宿主 Layer::OnEvent:
  if (gui::UISystem::HandleEvent(event) && 事件被 UI 消费) return true;  ← 播放模式接线



```

编辑态（未播放）：`EditorLayer` 对场景**只调** `RefreshTransforms` + `RenderUI`，  
不调 `Scene::Update`——与现有编辑态/播放态分离模型一致；UI 在编辑态强制 normal 状态显示。

* * *

## 3\. 序列化格式

沿用 scene v1 结构，组件字段进 `components[]`，**不 bump version**（新类型对旧引擎是"未知组件跳过"，向后兼容）。示例：

```json
{ "id": 8, "name": "MainCanvas", "active": true,
  "transform": { "pos": [0,0], "rot": 0, "scale": [1,1], "parent": 0 },
  "components": [
    { "type": "UIRoot", "reference": [1280,720], "scaleMode": "matchWidthOrHeight", "match": 0.5 },
    { "type": "UILayout",
      "anchorMin": [0,0], "anchorMax": [1,1],
      "offset": [0,0,0,0], "pivot": [0.5,0.5] }
  ]},
{ "id": 9, "name": "StartButton", "transform": { "...": "parent: 8" },
  "components": [
    { "type": "UILayout", "anchorMin": [0.5,0.5], "anchorMax": [0.5,0.5],
      "offset": [-80,-24,160,48], "pivot": [0.5,0.5] },
    { "type": "UIImage", "texture": "textures/gui/button9.png", "sliced": true, "color": [0.25,0.45,0.8,1] },
    { "type": "UIButton", "onClick": "" }
  ]},
{ "id": 10, "name": "Label", "transform": { "...": "parent: 9" },
  "components": [
    { "type": "UILayout", "anchorMin": [0,0], "anchorMax": [1,1], "offset": [0,0,0,0] },
    { "type": "UIText", "text": "开始游戏", "font": "fonts/gui/noto16.fnt", "size": 20,
      "align": "center", "color": [1,1,1,1] }
  ]}



```

注意：

-   `UILayout.offset` 用 `[left, top, right, bottom]`（相对锚框四边），stretch 与定点两种用法一套字段表达，避免 Unity 的 anchoredPosition/sizeDelta 双套语义；
-   运行时状态（hover/pressed/focus/脏标记/指针缓存/回填的纹理指针）**一律不进 JSON**；
-   `UIButton.onClick` 本期存空占位（回调由代码注册，同 Animator.onEventFrame 的模式），不做字符串反射。

* * *

## 4\. 里程碑与实施步骤

### M1 布局 + 渲染 + 编辑器静态创建（核心里程碑）

| 步骤 | 内容 | 注意点 |
| --- | --- | --- |
| 4.1 | `GuiRect.h`：锚点纯函数 `ResolveRect(anchorMin, anchorMax, offset, pivot, parentRect)`；单元测试先行 | 坐标 y 向下、UI 空间原点**左上角**；引擎世界坐标是"中心原点 y 向下"（Camera2D），转换只写在 GuiRender 一处，布局层全部 UI 空间 |
| 4.2 | `UILayout` 组件：序列化字段 + `WorldRect()` 惰性脏重算 + 沿 Transform 父链找父 UILayout | 脏标记仿 `Transform::MarkDirtyRecursive` 的子树模式；父链上**跳过**无 UILayout 的实体（允许 UI 树里夹普通分组实体）；实体 Transform 的 position 不参与 UI 布局（避免双重真相），Inspector 上对此给出说明 |
| 4.3 | `UIRoot` 组件：referenceResolution + scaleMode(fallback/constantPixel/match) + 视口→UI 缩放；`Update` 里做「自根向下」重算调度 | 视口尺寸每帧由 UISystem::BeginFrame 注入——编辑器 SceneView 的 FBO 尺寸 ≠ 窗口尺寸，**不能**在 UIRoot 内部查窗口；scaleMode 默认 constantPixel(1 UI 单位=1 像素)，match 模式在 reference 与视口比例不符时缩放 |
| 4.4 | `UGraphic` 基类 + `GuiRender::RenderUI(Scene&, ctx)`：遍历 UIRoot 实体 → 深度优先画子树（父先子后），UIImage 纯色/贴图/九宫格 | 提交时 `layer` 取 ctx 高段(≥100) + `AllocateOrderRange` 逐元素申请 order——**排序键含 y 中心**，UI 元素上下叠放顺序必须靠 order 而非 y；九宫格 = 1 个 center + 4 边 + 4 角共 9 quad |
| 4.5 | `UIText`：接入 `foundation/TextRenderer`（Measure + Draw，topLeft 由 UILayout+align 算出） | TextRenderer 需宿主注入 `FontData*+ITexture*` 借用指针；UIText 只存 `fontPath`，回填走 `gui::FontRegistry::Bind(scene)`（对齐 SpriteRenderer 的 path 回填约定）；文本绘制逐字 order 用 TextRenderer 内部逻辑，勿再自行 +1 |
| 4.6 | 字体资产管线：`assets/fonts/gui/`（Noto Sans SC OFL 子集，3500 常用汉字 + ASCII，Hiero/msdf 生成 BMFont `.fnt+.png`），OFL LICENSE 同目录保留 | OFL 允许子集与再分发但**必须随附授权**；缺字形必须有占框（□），否则排版宽度会静默错位；中文一级字库 16–24px 单张 2048² 以内 |
| 4.7 | 注册链：`SceneSerializer.cpp` 的 `RegisterBuiltinComponents()` 末尾加 `gui::RegisterGuiComponents()`（1 行 + 1 include）；`GSEngine.vcxproj`/`filters` 补全部新文件 | 这是**引擎既有文件的唯一改动点**；注册放静态库内保证游戏工程无需手动调用；.vcxproj 无 glob，每加一个文件两个工程文件都要登记，漏了链接期才报 |
| 4.8 | 编辑器：`GuiDrawers.cpp` 注册 UIRoot/UILayout/UIImage/UIText 四个绘制器 + RegisterRemove；`PropertyRegistry::RegisterBuiltinDrawers()` 末尾加 `RegisterGuiDrawers()` | 绘制器走现成「逐字段 diff → ComponentFieldCommand」会话模式，字段名与 ToJson 键一一对应；texture 字段复用「使用所选」按钮机制 |
| 4.9 | 编辑器：HierarchyPanel 右键菜单加「UI ▸ Canvas / Image / Text / 空 UI 节点」——建实体走现成 `SceneStructureCommand`（JSON 文本快照撤销，天然覆盖组件增删） | 「Canvas」= UIRoot+UILayout(stretch 全屏)；Image/Text = UILayout+对应 graphic；若场景无 UIRoot 则自动先建（对齐 Unity 行为） |
| 4.10 | 编辑器：SceneViewPanel 在 `Scene::Render` 后调 `gui::RenderUI`；选中 UI 实体时按 `WorldRect` 画选框（替代/叠加现有 OBB 框） | 编辑态禁 hover/pressed 视觉（传 `PropertyMode::ReadOnly` 同理给绘制一个 "editor" 标志）；F 聚焦、拾取点选 M1 仍走实体级，rect 精确拾放置 M2 |
| 4.11 | 验收 | 编辑器场景里搭静态 HUD（分数文本+血条底+面板九宫格），保存→重开→视觉零差异；`SaveToString` 两次调用逐字节相等（diff 可比对约定不破）；GuiRect 单测覆盖 corner 锚/stretch/中心锚三类 |

### M2 交互与输入路由

| 步骤 | 内容 | 注意点 |
| --- | --- | --- |
| 4.12 | `UISystem`：帧输入快照（鼠标 UI 空间位置/按下/松开）、命中链（深度优先逆序找最上层 UGraphic 所属交互实体）、hover/press/focus 状态 | 「只路由不翻译」：UISystem 不读 InputAction 配置文件，宿主喂原始值；键盘焦点用栈（模态压栈），与老 UIManager 的哲学一致但代码独立 |
| 4.13 | `UIButton`：normal/highlighted/pressed/disabled 颜色块 + `onClick` 回调；`UIToggle`/`UIToggleGroup`：勾选视觉（用 UIImage 子实体或自绘对勾框）+ `onValueChanged(bool)` | 状态机放交互基类，颜色三件套序列化；ToggleGroup 通过 `Get<UIToggleGroup>()` 于父实体——同 Unity 语义；**按下与松开必须在同一元素才触发 click**（Unity 语义，防止滑出误触） |
| 4.14 | `UISlider`：轨道+填充两块 quad，拖动改 value，`onValueChanged(float)` | 拖动中的值变化**不**在每帧 Update 里改实体结构，防组件重入；精度显示交 Inspector，值本身 float |
| 4.15 | 事件接线：`EditorLayer::OnEvent` 播放模式下先喂 `UISystem::HandleEvent`，被消费的事件吞掉；暴露 `IsPointerOverUI()` 供游戏层做世界输入门控 | 沿用编辑器既有「输入门控」心智：ImGui 捕获 → UI 捕获 → 世界的三级顺序，ImGui 优先不变；停止播放回滚快照时 `UISystem::Reset()` 清 hover/focus（防悬空指针，老 UI M6.4 的教训） |
| 4.16 | 验收 | 播放模式：按钮点击变暗并触发日志；Toggle 组互斥；滑条拖动 60fps 无跳变；指针悬 UI 上时世界输入被吞；停止播放后状态干净 |

### M3 排版容器与编辑器体验完善

| 步骤 | 内容 | 注意点 |
| --- | --- | --- |
| 4.17 | `UIStackLayout`：direction(v/h)、spacing、padding、childAlignment；Update 里按子序重排 UILayout 的定点锚 offset | 只重排「子为固定尺寸」的情形；被排子的 offset 会被布局覆写——Inspector 给出「由布局组控制」灰显提示，避免用户手改后困惑 |
| 4.18 | `UIScrollRect`：content rect 夹取 + 拖拽/滚轮偏移 + `RenderUI` 时逐 quad CPU 矩形裁剪（实现 RectMask2D 语义） | 裁剪在提交前把 quad 与视口 rect 求交、重算 uv——纯 CPU，不需要模板测试；内容超屏才裁，早退保持合批 |
| 4.19 | 场景视图 UI 编辑增强：rect 边框常显（仅 UI 实体）、拖拽改 UILayout offset（一次拖拽=一条撤销，走 ComponentFieldCommand）、rect 精确拾取 | 拖拽改的是 offset 不是 Transform.position——两控件在 Inspector 同步显示；播放模式禁止任何 UI 编辑（对齐现有「允许看禁止改」） |
| 4.20 | 默认主题资产：`assets/textures/gui/` 一套中性九宫格（按钮底/面板/滑条轨道），`UIRoot` 可选 defaultTexture | 自绘 8–16px 九宫格或用 CC0 图集（登记来源）；UI 模块**代码零硬编码资源路径**，缺纹理时回退纯色 quad 保证空工程可跑 |
| 4.21 | 验收 | 用 StackLayout 排一列 6 个按钮无需手对坐标；ScrollRect 装 20 行文本可拖拽滚动且滚出区被裁；层级拖拽改父对 UI 子树生效且撤销一步还原 |

### M4（登记不做，留扩展位）

Grid 布局、World-space UI、Mask 模板测试、文本自动缩放(ContentSizeFitter)、按钮 sprite-swap 过渡、数据绑定。  
扩展点已在架构预留：UGraphic 加子类不改基类；UISystem 换命中实现不改组件；`RegisterGuiComponents` 单点注册。

* * *

## 5\. 工程一致性检查单（每个 PR 过一遍）

1.  新文件同时登记 `GSEngine.vcxproj` + `.filters`（编辑器文件另进 `GSEngineEditor.vcxproj`）；
2.  `/std:c++20` `/utf-8`，局部变量不得遮蔽成员（/we4458 直接报错）；
3.  组件不持有 `Entity*`、不缓存兄弟组件指针；
4.  序列化只存参数，运行时状态不进 JSON；两次 Save 输出逐字节稳定；
5.  framework 层不 include imgui/SDL 头、不直接读文件（纹理/字体走「path+回填」）；
6.  `editor/core/` 不得 include imgui——GuiDrawers 归 `editor/ui/`；
7.  每个里程碑在 `log/添加通用UI组件.md` 追加实施记录（对齐既有 log 体例）；
8.  老 `framework/ui/` 与新 `framework/gui/` 相互 include 数量恒为 0（防未来"顺手复用"）。

## 6\. 风险表

| 风险 | 影响 | 缓解 |
| --- | --- | --- |
| 三套坐标空间（世界中心原点 / UI 左上原点 / 编辑器 FBO）换算写散 | 差一两个像素的疑难错位，遍布绘制与命中 | 换算函数集中在 GuiRender/UISystem 各一处，M1.4.1 起单测钉死；UI 命中与绘制共用同一 `WorldRect` 出口 |
| SpriteBatch 排序键含 y 中心，UI 叠放顺序被 y 打乱 | 子盖父、后建盖先建不一致 | 每元素独立申请 order 区间（AllocateOrderRange 语义保证后申请的必压先申请的） |
| 播放模式快照回滚后 UISystem 持旧指针 | use-after-free（老 UI M6.4 同款） | 回滚钩子强制 `Reset()`；UISystem 每帧 BeginFrame 重解析命中，不跨帧缓存实体指针 |
| 字体子集缺字 | 界面出现方块/漏排 | 生成管线带覆盖率报告（对一级字库断言 100%）；缺字显式占框 + WARN 一次 |
| 编辑器视口尺寸随窗口变化触发全树重布局 | 拖窗口时卡顿 | 布局脏仅在视口比例实际变化时置位；match 模式用单一 scale 标量，重算 O(节点数) 且节点数百级 |
| UI 实体误挂 SpriteRenderer 或反向嵌套 | 双重绘制/布局脱节 | RenderUI 与 Scene::Render 按组件类型互斥渲染；编辑器对「UILayout+SpriteRenderer 共存」给 WARN，不做硬禁 |

## 7\. 里程碑总览

| 里程碑 | 交付 | 预估规模 |
| --- | --- | --- |
| M1 | 布局+绘制+序列化+编辑器静态创建（4 组件 + 字体管线） | 新增 ~10 文件，引擎既有文件改动 2 处（SceneSerializer.cpp + vcxproj） |
| M2 | 输入路由 + 3 交互组件 + 播放模式接线 | 新增 ~5 文件，编辑器改动 2 文件 |
| M3 | Stack/Scroll + 场景视图 rect 编辑 + 默认主题 | 新增 ~3 文件，编辑器改动 2 文件 |

* * *

## 8\. 第二阶段扩展方案（P2）：不做项复审与实施计划

> 前置事实：M1（布局/渲染/静态创建）、M2（交互与输入路由）、M3（Stack/Scroll/场景编辑/默认主题）已落地并验收，M8.4 已把 `UIRoot.renderMode` 形式化为枚举（本期仅 `Overlay`）。实施过程与设计决定见 `log/新增UI系统.md`（M1–M3 + 字体过滤修复 + 架构去重）。  
> 本节定位：针对 §1.2「不做」**前三项**做合理性复审（结合 Unity uGUI 真实语义），并给出可执行、可持续扩展的 P2 里程碑计划。  
> 命名说明：本文件 `M1–M4` 已被占用；为避免与《场景整合方案计划书》的 M8 混淆，本方案里程碑统一用 **P2-E1 … P2-E6** 编号。

## 8.0 复审与扩展的总体原则

1.  **只做加法，不改地基**：不修改 `Component/Entity/Scene/Transform` 基类，不新增 System 调度器；一切新能力以「新组件 + 既有渲染/布局/路由管线挂钩」实现。
2.  **不碰 GPU 层**：继续复用 `IRenderer2D`（`DrawSprite/DrawQuad/AllocateOrderRange`）与 CPU 裁剪；凡必须改模板缓冲/着色器的项（如真正的 stencil Mask）默认不纳入，只在文档登记扩展位并说明代价。**唯一例外**：真 3D World Space（P2-E6）——经确认**必做**，它必然触及 3D 管线与 UI 着色器，故单独立项、按需求实施，但仍须遵守「渲染器不读文件、不持资源、着色器源码由上层传入」的分层约定。
3.  **框架零资源依赖**：纹理/字体一律「path + `AssetRef`（稳定 guid）+ 运行时非拥有指针」，由宿主（编辑器 `SceneTextureBinder` / 游戏层）回填；`framework/gui` 不 include imgui/SDL/GL/VK、不读文件、不查窗口。
4.  **序列化只存参数**：动画进度、裁剪矩形、测量缓存、滚动偏移等运行时状态一律不进 JSON；两次 `SaveToString` 逐字节稳定；新增字段/枚举必须对旧存档缺省兼容（缺字段静默默认，未知值回落 + 只 WARN 一次）。
5.  **扩展点优先于特权实现**：新能力尽量通过「抽象接口 + 多实现」接入，而非在既有类里堆 if。例如布局用「布置器」、测量用「测量接口」、描边阴影用「图形装饰器」、过渡用「过渡模式枚举」。

## 8.1 「不做」前三项复审（结合 Unity uGUI）

### 8.1.1 第一项：Canvas 三种 Render Mode / World Space UI / 多 Canvas 合批策略

**Unity 事实**

-   Render Mode 三态：`Screen Space - Overlay`（独立叠加，永远在最上，不随相机透视/遮挡）；`Screen Space - Camera`（绑定某相机，在相机近平面内、受透视、可被 3D 遮挡）；`World Space`（画布是世界中一个可旋转缩放的平面，可被任意相机看到、用世界射线交互，用于「场景内 UI/终端」）。
-   多 Canvas：Unity 每个 Canvas 是独立批次根，**跨 Canvas 默认不合批**（仅同 Canvas 内、同材质/纹理且相邻才合并）。多 Canvas 的主要价值是「把会频繁变化的内容与静态内容拆开，减少重建（Rebuild）开销」，而非跨 Canvas 合批。

**本项目现状**

-   已是「每个 `UIRoot` 一个独立的屏幕空间 `BeginScene/EndScene` 段」，`MakeCanvasCamera` 只按视口尺寸 + 缩放构造正交相机，与场景相机完全解耦（M1/M8.4 已实现 Overlay 语义）。
-   `UIRootRenderMode` 枚举已存在且仅 `Overlay`，`FromJson` 对未知值回落 + WARN 一次——扩展位已就绪。

**复审结论：原判定不合理——World Space 必做；Screen Space - Camera 顺带纳入；多 Canvas 合批仍不做**

> **关键纠正（依据 Unity 官方 Canvas 文档）**：`World Space` 模式把 UI 当成「摆在场景里的一个平面对象（plane object in the scene）」——平面不必朝向相机、可任意摆放/旋转/缩放；尺寸由 RectTransform 决定，屏幕上大小取决于相机视角与距离；其它场景物体可穿过它前后。这正是当前 GSEngine 缺失的能力：现在所有 UI 都经 `RenderUI` 用独立屏幕相机画成**叠加层**，既不在世界坐标里、也不随场景相机移动，编辑器里永远浮在 3D 世界之上，无法像普通物体那样在场景中摆放编辑。**所以必须实现 World Space。**

-   **编辑期语义**：世界空间 UI 在编辑器 Scene 视图用**场景相机**绘制，随视图平移/缩放，其位置/旋转/缩放就是所在实体的 `Transform`；可像普通实体一样选中、移动、Gizmo 变换。Overlay UI 维持现状（屏幕叠加、不随相机）。
-   **运行期语义（与 Unity 一致）**：世界空间 UI 由**能渲染它的相机**拍摄才可见；若游戏里没有相机覆盖该 UI（不在视锥内 / 在相机背后 / 没有相机渲染它），运行时不可见——但它仍在编辑器 Scene 视图可见可编辑。游戏内要显示，需让游戏相机（或专用 UI 相机/层）渲染它。这正对应你说的「没有专门 UI 相机时运行看不见、只能在编辑器编辑」。
-   **Screen Space - Camera**：按 Unity 定义「本质就是贴着某台相机、固定在相机前方 `planeDistance` 处的 World Space UI」，在 World Space 落地后是它的一个特例（画布变换跟随目标相机），顺带实现、成本很低。
-   **工程能力分层与目标（重要）**：本引擎 2D 走 `Camera2D`（正交、无 X/Y 倾斜、`SpriteBatch` 无深度）、3D 走 `Renderer3D`（透视 + 深度），且 2D 段恒在 3D 段之上、两者不共享深度。经确认**目标是真 3D World Space**，故分两阶段、且都以「必做」对待：
    -   **E5（必做前置，接入骨架）**：打通 `renderMode` / 世界画布数据（`Transform` 为世界变换来源）/ 世界相机输入 / 编辑器 Scene 视图集成 / 拾取入口 / 运行时相机接线——这部分 E5、E6 共用；渲染可先用 2D 平面做临时联调可视化。
    -   **E6（必做，真 3D，最终交付形态）**：新增 3D UI 批渲染 + UI 着色器（GL/VK）+ 3D 文本 + 与 3D 共享深度、正确遮挡 + 世界射线拾取；任意朝向/透视/被 3D 遮挡。需与《场景整合方案计划书》协调「2D 恒在 3D 之上」的深度口径（前置依赖）。
-   **多 Canvas 合批策略**：纯性能优化，非功能缺口；继续保持「不跨 Canvas 合批」，登记性能建议、不改代码。

### 8.1.2 第二项：Mask 模板测试 / Outline / Shadow / GridLayoutGroup / ContentSizeFitter / Dropdown

**Unity 事实**

-   `Mask`（基于模板缓冲 stencil，可裁任意图形）与 `RectMask2D`（矩形裁剪、无 stencil、开销低）是两种机制；多数「列表/滚动」用 RectMask2D 即可。
-   `Outline`/`Shadow`：legacy `Text` 通过**复制顶点**（固定偏移）实现，不依赖着色器；`Image` 无内置。
-   `GridLayoutGroup`：按固定单元格尺寸做网格排布。
-   `ContentSizeFitter`：依据内容的 preferred/min size **自适应自身尺寸**（常与 LayoutGroup、Text 配合）。
-   `Dropdown`：复合控件（按钮 + 模板项 + 展开列表 + ToggleGroup + 可选 ScrollRect）。

**本项目现状**

-   `RectMask2D` 语义已由 `UIScrollRect` 的「CPU 矩形裁剪 + 求交重算 UV」实现（M3），但**裁剪与滚动耦合在同一个组件**里。
-   无 Grid 布局、无 Fitter、无 Outline/Shadow、无 Dropdown；`IRenderer2D` 无 stencil，着色器固定。

**复审结论：多数合理，宜分层处理（Grid/Fitter/Outline/Shadow 应做；stencil Mask 继续不做、改做矩形遮罩组件化；Dropdown 延后）**

-   **Mask 模板测试**：需要模板缓冲 + 渲染器/着色器改动，直接触及 GPU 层，违背既定分层，**首版继续排除是合理的**；但应把现有矩形裁剪从 `UIScrollRect` 抽出为独立 `UIRectMask` 组件（共享同一 clipper），提升复用与解耦——纳入 P2-E3。
-   **Outline/Shadow**：可用「偏移重复绘制」在 CPU 侧实现，零 GPU 改动，**建议纳入**（P2-E3，优先支持 `UIText`，可平滑扩展到 `UIImage`）。
-   **GridLayoutGroup**：纯布局，与 `UIStackLayout` 同构，**建议纳入**（P2-E2）。
-   **ContentSizeFitter**：需先有「preferred size 测量」的通用契约，**建议纳入但先加测量抽象**（P2-E2）。
-   **Dropdown**：改动面大（弹层/顶层排序/外部点击收起/数据绑定），**建议延后或按需**（P2-E4，采用「模板式」而非动态建实体）。

### 8.1.3 第三项：sprite swap / animation 式按钮过渡（只做颜色过渡）

**Unity 事实**

-   `Button.Transition` 三种：`ColorTint`（改目标图形颜色）、`SpriteSwap`（切换目标图形每态 sprite）、`Animation`（交给 Animator 状态机）。

**本项目现状**

-   `UIInteractive` 只做四态颜色（`StateColor/StateTint`），状态本身由 `UISystem` 的 hover/press 推导、不落库（M2 设计，正确且应保留）。

**复审结论：原排除偏保守，建议纳入**

-   **SpriteSwap**：低耦合。给 `UIInteractive`/`UIButton` 增「过渡模式 + 每态精灵（`AssetRef`）+ 目标图形引用」，状态切换时改目标 `UIImage` 的运行时纹理指针即可；纳入 P2-E1。
-   **Animation 式过渡**：不引入 Animator（过重）。用轻量补间（颜色/透明度/缩放 lerp + 时长 + 缓动）实现「animation 式」观感，由 `UISystem` 每帧注入时间驱动，进度不入序列化；纳入 P2-E1 作为过渡枚举第三态 `Tween`。

### 8.1.4 复审判定汇总

| 不做项 | 子能力 | Unity 对照 | 原排除合理性 | P2 处理 |
| --- | --- | --- | --- | --- |
| 一、Canvas/World Space/合批 | Overlay | Screen Space-Overlay | 合理（已实现） | 保持 |
| 一 | Screen Space-Camera | 绑相机、受透视、可被遮挡 | 偏保守 | **P2-E5 纳入（先透视不遮挡）** |
| 一 | World Space | 世界平面、可任意朝向/透视、被 3D 遮挡 | **不合理（编辑器痛点，必做）** | **P2-E5 接入骨架（必做前置）+ P2-E6 真 3D（必做，最终形态）** |
| 一 | 多 Canvas 合批 | 跨 Canvas 不合批 | 合理（属优化） | **不做，登记性能建议** |
| 二 | Mask 模板测试 | stencil 任意裁剪 | 合理（需改 GPU） | **不做；改做 UIRectMask（P2-E3）** |
| 二 | Outline/Shadow | 复制顶点 | 偏保守 | **P2-E3 纳入（CPU 偏移）** |
| 二 | GridLayoutGroup | 网格排布 | 偏保守 | **P2-E2 纳入** |
| 二 | ContentSizeFitter | 内容自适应尺寸 | 偏保守 | **P2-E2 纳入（先加测量接口）** |
| 二 | Dropdown | 复合控件 | 合理（重量级） | **P2-E4 延后/按需（模板式）** |
| 三 | SpriteSwap | 每态精灵切换 | 偏保守 | **P2-E1 纳入** |
| 三 | Animation 过渡 | Animator | 合理（不引 Animator） | **P2-E1 纳入（轻量补间替代）** |

## 8.2 扩展点设计（一致性 + 高扩展低耦合的落点）

> 目标：每个新能力都「挂」在稳定的接缝上，而不是在既有类里散点 if。下列接缝尽量一次设计到位，后续同类需求只加实现。

| 接缝 | 位置（现状） | 扩展方式 | 新增能力如何接入 |
| --- | --- | --- | --- |
| 渲染四边形成交 | `GuiRenderContext::SubmitQuad` / `UGraphic::Draw` | 不变 | 新图形组件继承 `UGraphic` 实现 `Draw` 即可 |
| 布局遍历 | `UpdateLayout → LayoutRecursive → ArrangeStack` | 增加「布置器」调用点 | `UIGridLayout` 增加 `ArrangeGrid`（与 Stack 并列，互不继承） |
| 尺寸测量 | 目前无 | **新增测量接口**（`UIGraphic::MeasurePreferred` 默认 0，`UIText/UIImage` 覆盖，容器向子汇总） | `UIContentSizeFitter` 只读测量、只改自身尺寸 |
| 裁剪 | `GuiClipRenderer` + `AssignClipRecursive`（绑定 `UIScrollRect`） | **抽出「裁剪提供者」集合**（`UIRectMask` 与 `UIScrollRect` 均向其压矩形） | `UIRectMask` 独立组件；`UIScrollRect` 复用同一 clipper |
| 图形装饰 | `RenderTree` 中 `graphic->Draw` 前后 | **新增 `UGraphicEffect` 抽象（装饰器）** | `UIShadow/UIOutline` 实现，按固定优先级依次调用 |
| 交互过渡 | `UIInteractive::StateTint/DrawVisual` | 增加「过渡模式 + 每帧时间」输入 | `ColorTint / SpriteSwap / Tween` 三态，状态推导逻辑不动 |
| 画布相机 | `MakeCanvasCamera(viewport, scale)` | 按 `renderMode` 分支 | `ScreenSpaceCamera` 用目标相机投影；`WorldSpace` 预留 |
| 组件注册 | `GuiComponents::RegisterGuiComponents()` | 单点追加 `SceneSerializer::Register<T>()` | 每个新组件一行 |
| 资源回填 | `SceneTextureBinder::NeedsRebind/BindEntity` | 追加类型分支 | 每态精灵/弹层精灵等由同一处统一回填 |

**关键约束（务必守住）**：

-   组件**不持 `Entity*`、不缓存兄弟组件指针**；跨实体引用（如 SpriteSwap 的目标图形、Dropdown 的模板）一律存 `EntityId` + 世代校验，或每帧 `Get` 现查。
-   新字段缺省必须等价于旧行为（例如 `transition` 缺省 = `ColorTint`，`renderMode` 缺省 = `Overlay`），确保旧 `.scene` 打开后视觉零变化、`SaveToString` 两遍逐字节一致。
-   任何「需要改 GPU/着色器」的能力（stencil Mask、shader 描边）**不进入本轮代码**，只在本文档登记为扩展位并写明代价。

## 8.3 里程碑与实施步骤

### P2-E1 交互过渡系统：SpriteSwap + 轻量补间（对应第三项）

**目标**：`UIInteractive` 支持 `ColorTint / SpriteSwap / Tween` 三种过渡模式，状态仍由 `UISystem` 推导、不落库；旧存档默认 `ColorTint` 行为与现状逐字节一致。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E1.1 | 新增 `UITransitionMode { ColorTint, SpriteSwap, Tween }`；`UIInteractive` 增 `transition`、目标图形引用（`EntityId targetGraphic`，0 表示本实体 `UIImage`）、每态精灵 path/`AssetRef`（normal/highlighted/pressed/disabled）、补间参数（`durationMs`、缓动、目标缩放/透明度）。序列化只存参数与 `AssetRef` | 目标引用用 `EntityId`+世代校验，**绝不存 `UIImage*`**；`transition` 缺省 `ColorTint`，`FromJson` 遇到未知模式回落 `ColorTint`+WARN 一次 |
| E1.2 | SpriteSwap 生效：状态变化时把目标 `UIImage` 的**运行时纹理指针**指向对应态纹理；缺某态回退 normal | 每态纹理是非拥有运行时指针，由 `SceneTextureBinder` 一并回填（`NeedsRebind` 加 UI 类型、`BindEntity` 增加每态 path→texture）；缺纹理回退纯色 + WARN，不得让按钮消失 |
| E1.3 | Tween：`UISystem::BeginFrame` 注入累计时间（新增 `Now()/DeltaMs()` 只读查询）；`UIInteractive` 记录「进入当前态的时刻 + 起点值」，`StateTint/StateColor` 按 eased 进度插值 | 编辑态无 dt → 直接呈现目标态（进度视为 1），避免编辑器停在半程；停止播放 `UISystem::Reset()` 清进度；进度字段不序列化 |
| E1.4 | `UIButton` 切到新过渡机制（默认仍 `ColorTint`）；`UIToggle/UISlider` 不受影响（它们的状态色走同一基类，只是可选接入 SpriteSwap/Tween） | 保持 M2「按下与松开同一元素才 click」「状态只推导不存储」不变；回归 262 项 M2 断言 |
| E1.5 | 编辑器：`GuiDrawers` 增「过渡模式 / 每态精灵（复用『使用所选』按钮）/ 补间时长与曲线」；`HierarchyPanel` 创建按钮默认 `ColorTint` | `ComponentFieldCommand` 回填白名单同步扩展（涉及运行时纹理指针的字段）；Inspector 提交后需触发重绑 |
| E1.6 | 验收 | 悬停精灵切换正确；200ms 颜色补间无跳变、无闪烁；旧场景加载后按钮外观逐像素不变；`SaveToString` 两遍逐字节相等 |

**日志要点（写入 `log/新增UI系统.md`）**：E1.1~E1.6 逐步记录；重点记「目标引用策略（EntityId vs self）」「每态纹理回填路径」「Tween 时间源与编辑态处理」「旧档兼容验证结果」。

### P2-E2 布局增强：GridLayoutGroup + ContentSizeFitter（对应第二项）

**目标**：网格排布与内容自适应尺寸，全部沿用「每帧全量自顶向下重算」的布局管线，不引入脏标记。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E2.1 | **先定测量契约**：`UGraphic::MeasurePreferred(const Rect& available, TextRenderer*)` 默认返回 `{0,0}`；`UIText` 用 `TextRenderer::Measure` 返回文本包围盒；`UIImage` 返回纹理原始尺寸（无纹理返 0）；容器类向子汇总。同步确认测量与 `UIRoot` 缩放的换算（测量结果应为 UI 单位） | 测量**不得读文件**；无字体/无纹理返回 0 并跳过 fitter（不崩、不误撑）；文本测量依赖宿主注入的 `FontData`，编辑态与播放态一致 |
| E2.2 | 新增 `UIGridLayout`：字段 `cellSize`、`spacing`、`padding`、`startCorner`、`constraint(Flexible/FixedColumns/FixedRows)+count`、`childAlignment`；在 `LayoutRecursive` 内与 `ArrangeStack` 并列调用 `ArrangeGrid`，只重排「定点锚固定尺寸」的直接子节点，写回 `UILayout.offset.x/y` 并标 `layoutControlled` | 与 Stack 完全同构：跳过拉伸子与嵌套 `UIRoot`；受控子节点 Inspector 灰显复用现有 `layoutControlled` 机制；不要在 Grid 中改子节点宽高（只定位） |
| E2.3 | 新增 `UIContentSizeFitter`：`horizontalFit/verticalFit ∈ {Unconstrained, MinSize, PreferredSize}`；在子树布局完成后（**后序**）读取自身测量 / 子并集，改写自身 `UILayout.offset.z/w`（仅对固定尺寸轴生效） | 必须规定**单向依赖**：fitter 只改自己尺寸、不改子尺寸；若同一实体同时挂 LayoutGroup 与 Fitter，给出 WARN 并禁用其一，防止「父随子变⇄子随父排」的抖动循环；后序遍历要保证子先于父完成测量 |
| E2.4 | 注册 `GuiComponents`；`GuiDrawers` 增两个绘制器；`HierarchyPanel` 增加「UI ▸ Grid 容器 / 为所选加 ContentSizeFitter」菜单项（走 `SceneStructureCommand`） | 新组件登记进两个 vcxproj/filters；创建菜单保持「无 UIRoot 时同一撤销事务内自动补建 Canvas」逻辑 |
| E2.5 | 验收 | Grid 排 3×N 图标对齐正确、换行/约束切换正确；`UIText`+Fitter 后文本变长能撑开父面板且无抖动；`Save` 稳定、`layoutControlled` 不入 JSON |

**日志要点**：E2.1 记录「测量契约最终签名与语义」；E2.3 记录「后序布局顺序、循环依赖规避规则」；E2.5 记录 Grid/Fitter 组合的像素对齐与抖动实测。

### P2-E3 视觉装饰与裁剪组件化：UIRectMask + Outline/Shadow（对应第二项）

**目标**：把「矩形裁剪」从 `UIScrollRect` 抽出为独立 `UIRectMask`，并新增 CPU 偏移实现的 `UIShadow/UIOutline`；全程零 GPU 改动。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E3.1 | 新增 `UIRectMask` 组件（`showMaskGraphic` 可选），将 `AssignClipRecursive` 中「只有 `UIScrollRect` 能产生裁剪」改为「实现裁剪提供者即可产生裁剪」；`GuiClipRenderer` 的矩形求交 + UV 重算逻辑完全复用；`UIScrollRect` 内部改为调用同一裁剪提供机制（滚动偏移 + 可选 clip） | **这是对现有裁剪逻辑的重构**：先保证 `UIScrollRect` 行为、M3 的「嵌套裁剪 / 命中裁剪 / 滚动」用例全绿（969 项 UI 回归基线）再启用 `UIRectMask`；`UIRectMask` 与 `UIScrollRect` 同一实体时给出 WARN 并只保留一种裁剪来源 |
| E3.2 | 新增 `UGraphicEffect` 抽象（Decorator 组件）：`DrawEffects(ctx, rect, graphic, tint, phase)`；`RenderTree` 在 `graphic->Draw` 前后按固定优先级调用该实体上的 effect（建议至多一个或固定注册序） | effect 不持图形指针，通过 `RenderTree` 传入；effect 自身不触发裁剪之外的渲染状态变更；与 `UIInteractive` 染色叠加顺序固定（先 effect 后 tint 或反之，需在文档钉死） |
| E3.3 | `UIShadow`：`offset`、`color`（通常黑半透明）；在主体**之前**以 `rect+offset`、加深色再 `Draw` 一次（`UIText`/`UIImage` 通用） | 偏移按 `UIRoot` 缩放换算，避免不同分辨率下阴影比例失真；文本阴影 = 一次额外全量字形绘制，成本可控 |
| E3.4 | `UIOutline`：4 或 8 方向固定偏移重复绘制（先外后内）；与 `UIShadow` 可叠，规定 Shadow 先、Outline 后 | 文本描边成本 = 方向数 × 字形数，Inspector 给「超大字号/大量文本慎用」提示；**不改 `UIText` 内部**，通过「临时改 rect 偏移 + 临时改 color 再次 `graphic->Draw`」实现，避免污染 `UIText` |
| E3.5 | 注册 + `GuiDrawers` 绘制器 + 创建/添加菜单；纯参数组件无需 `SceneTextureBinder` 新增 | effect 组件注册进 `GuiComponents`；菜单项走结构命令 |
| E3.6 | 验收 | `UIRectMask` 裁出矩形/圆角内容且拾取命中与视觉一致；文本 1px 四向均匀描边；`UIScrollRect` 裁剪行为回归通过；`Save` 稳定 |

**日志要点**：E3.1 记录裁剪重构的边界与回归数据（969 项基线必须全绿）；E3.2 记录 effect 优先级与染色叠加顺序；E3.3/E3.4 记录描边/阴影的偏移换算与性能实测。

### P2-E4 Dropdown 复合控件（对应第二项，延后 / 按需）

**目标**：数据驱动的下拉选择，尽量不改渲染与路由；**默认采用「模板式」**（场景内预置 Button + Panel + List + ToggleGroup 模板，Dropdown 只控制显隐与数据），而非运行期动态建实体。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E4.1 | 结构选型定稿：模板式（贴合 Unity、命中/裁剪/滚动全部复用现有机制）优先；备选「虚拟弹层渲染」仅在确实不想落模板实体时采用 | 不动态建实体 = 不破坏 `SceneStructureCommand` 撤销语义；模板子实体作为 Dropdown 的子树存在，随父保存 |
| E4.2 | `UIDropdown` 数据：`options: vector<{text, sprite(AssetRef)}>`、`value/index`、`onValueChanged(int)`；序列化 options 文本数组 + 每项 `AssetRef`（可选） | 运行时只存 index 与回调；回调不序列化；options 里精灵同样走 `SceneTextureBinder` 回填 |
| E4.3 | 交互：点击展开/收起；展开时为列表项提供 hover/click；点击项更新 index + 回调 + 收起；**点击外部收起** | 展开层需压过同 Canvas 其它元素（同屏幕段内用高 order 段或独立 popup layer，但仍在同一 `UIRoot` 屏幕段）；外部点击收起要求 `UISystem` 暴露「本次点击是否落在 UI 之外/落在其它实体」的信息（可新增只读查询） |
| E4.4 | 编辑器：`GuiDrawers` 编辑 options（多行文本表格）、预览；`HierarchyPanel` 提供「UI ▸ Dropdown（模板）」一键创建模板子树 | 模板子树创建走一次 `SceneStructureCommand`（整体可一步撤销） |
| E4.5 | 验收 | 选择项更新显示文本/图标、回调触发一次、点外部收起、播放停止后恢复快照、撤销可一步还原整棵模板 |

**日志要点**：记录「模板式 vs 虚拟渲染取舍理由」「popup 层序方案」「外部点击收起的路由实现」。若排期紧张，E4 整体作为可选里程碑，不阻塞 E1–E3/E5。

### P2-E5 World Space 接入骨架与数据/接线（必做前置；渲染终态见 E6）

**目标**：先把「UI 活在世界坐标里」所需的数据模型、渲染入口、编辑器集成、拾取入口、运行时相机接线打通——这部分 **E5/E6 共用**。渲染可先用 2D 平面过渡联调，最终由 E6 的 3D 管线替换；E5 定下的 `renderMode` / `worldScale` / `Transform` 来源 / 世界相机输入 / 拾取入口全部保留。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E5.1 | `UIRootRenderMode` 增 `WorldSpace`、`ScreenSpaceCamera`；补 `ToString/Parse`；`FromJson` 未知值回落 `Overlay`+WARN 一次；`GuiDrawers` renderMode Combo 增三项 | 旧档缺字段默认 `Overlay`；序列化字符串用 `"worldSpace"/"screenSpaceCamera"`；缺省兼容、两次 `Save` 逐字节稳定 |
| E5.2 | `UIRoot` 增世界画布参数：`worldScale`（UI 单位→世界单位）；世界空间下画布尺寸=`referenceResolution × worldScale`；画布的世界位置/旋转/缩放取自所在实体 `Transform`（**不另存，避免双重真相**）；`ScreenSpaceCamera` 额外 `cameraEntityRef`(`EntityId`)+`planeDistance` | 组件不持相机指针；`Transform` 为唯一世界变换来源；`ApplyLayout` 对 WorldSpace 用 `canvasRect={0,0,refX,refY}`（不随视口变），Overlay 维持 `viewport/scale` |
| E5.3 | 渲染入口：`RenderUI` 增「世界相机」输入与 `renderMode` 分支——Overlay 用 `MakeCanvasCamera`，WorldSpace 用宿主角色的世界相机；E5 阶段可先用 `GuiCanvasTransformRenderer`（2D 平面过渡）验证连线 | 该接口/装饰器在 E6 保留、仅替换渲染后端；世界相机为空 → 该 root 不画 + WARN 一次（不崩、不黑屏） |
| E5.4 | 编辑器集成：`SceneViewPanel::RenderScene` 为 WorldSpace root 用场景相机绘制（与屏幕相机段分离）；世界空间 UI 选中框按世界坐标绘制；拖拽移动的是画布实体 `Transform`（不是 `UILayout.offset`），子元素仍按 `UILayout.offset` 编辑；播放态禁止编辑 | 与现有 `DrawUIEditOverlays`（屏幕空间选框）分两条路径；不再假设「UI 永远屏幕空间」；Overlay 旧行为逐像素不变 |
| E5.5 | 拾取入口：新增 `PickUIEntityWorld(scene, worldPoint)`（E5 阶段先用 2D 逆变换；E6 换成射线-平面求交）；`PickUIEntity`（屏幕空间）保持 | 正变换/逆变换**共用同一变换函数**，加互逆单测 |
| E5.6 | 运行时接线：游戏层 / `EditorLayer` 播放态把游戏相机喂给 `RenderUI`；无相机覆盖时世界空间 UI 不绘制（符合 Unity 语义）；可选「专用 UI 相机/分层渲染」后续增强 | 「世界 UI 需相机渲染」是预期语义而非 bug；文档写明「编辑器可见 / 运行时不可见」区别，Inspector 对 WorldSpace 画布给提示 |
| E5.7 | 验收（骨架基线） | `renderMode`/`worldScale` 序列化往返稳定；编辑器世界坐标可见、可拖拽、随场景相机平移缩放；Overlay 旧场景逐像素不变；作为 E6 的接入基线 |

**日志要点**：记录「`renderMode`/世界画布数据模型」「世界相机输入接口」「编辑器集成与拾取入口」「正/逆变换互逆验证」。

### P2-E6 真 3D World Space（必做：任意朝向 + 透视 + 被 3D 遮挡；最终交付形态）

**目标**：把世界空间 UI 作为真正的 3D 几何渲染——画布可任意平移/旋转/缩放、受透视、与 3D 物体共享深度并正确互相遮挡；编辑器 3D 视图可编辑，运行时由相机可见性决定显示。

**前置依赖与架构约束**：

-   现有 2D（`Camera2D` 正交、`SpriteBatch` 无深度）与 3D（`Renderer3D` 透视+深度）两套管线，且 2D 段恒在 3D 段之上、不共享深度（M8.3/M8.4 已知限制）。真 3D UI 必须走 3D 管线并解决深度整合，**与《场景整合方案计划书》协调该口径是本里程碑的前置**。
-   仍遵守分层：渲染器不读文件、不持有资源；UI 着色器源码由上层 `ShaderLibrary` 传入（GL/VK 双套 `.vert/.frag` + 预编译 `.spv`）。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E6.1 | UI 3D 批渲染：新增 UI 专用 3D 批（基于 `Renderer3D` 或独立 `IRendererUI`）——把 `UGraphic` 产出的四边形按画布 `Transform` 生成带 UV+颜色的 3D 顶点，按图集/字体图集批次化；`ShaderLibrary` 注册 UI 着色器（GL/VK） | 不能复用 `SpriteBatch`（无透视/深度）；每画布/纹理批次数需可控；纹理采样沿用 `LinearMinify`（字体清晰） |
| E6.2 | 3D 文本：让 `UIText` 字形四边形进入同一 3D 批（新增 3D 文本输出路径，或扩 `TextRenderer` 输出到 `IRendererUI`）；保持换行/对齐/缺字占框 | 3D 下字号由画布变换与相机距离共同决定；UI 图集与字体图集不同 → 批次切换；**不改 2D 文本既有路径**（回归 M1–M3） |
| E6.3 | 相机与投影：世界相机用透视（`Camera3D`）或按 `UIRoot.cameraEntityRef` 指定相机；画布 model 矩阵取实体 `Transform`（含任意朝向/非等比缩放需谨慎）；支持「专用 UI 相机/层」 | 相机为空/无效 → 不画+WARN；运行期无相机覆盖即不可见（Unity 语义）；非等比缩放的 UI 文本可能变形，建议限制等比 |
| E6.4 | 深度与透明排序：UI 与 3D 共享深度缓冲，透明 UI 走 alpha 混合；不透明先画、透明后画（或按画布整体排序）；被 3D 物体正确遮挡、可穿过其前后 | **与「2D 恒在 3D 之上」最大冲突点**，需与场景整合确定渲染段组织与深度清/复用策略；透明 UI 与半透明物体排序可能伪影，须明确规则 |
| E6.5 | 拾取：世界射线（相机 → 屏幕点）与各画布平面求交（任意朝向、单/双面），再转 UI 局部坐标命中；替换 E5 的 2D 逆变换 | 背向/侧向画布的射线求交判定；与 `UISystem`/编辑器拾取交接；画布可被遮挡时拾取应尊重遮挡（射线先命中 3D 则不选 UI，视需求） |
| E6.6 | 编辑器集成：SceneView **3D 视图**下用 `m_Camera3D` 绘制世界 UI，Gizmo 编辑（平移/旋转/缩放）、遮挡关系正确；播放态禁编辑；Overlay/2D 旧行为不变 | 渲染段组织：UI 3D 段需在 3D 段内或紧随其后且共享深度；与现有「2D 段在 3D 之后」顺序协调；2D 视图下的世界 UI 表现需明确（可透视相机或隐藏） |
| E6.7 | 双后端与性能：GL/VK 各跑编辑器验收；统计 drawcall / 三角形 / 字形 / 批次；给出性能预算 | 双后端着色器与深度附件差异；UI 透明批次多时合批策略、图集合并、按画布合并 |
| E6.8 | 验收 | 任意旋转/缩放画布透视正确；被 3D 立方体/墙体正确遮挡、穿过/在前关系正确；游戏相机看不到时不可见、编辑器可见可编辑；Overlay 旧场景逐像素不变；GL/VK 双后端一致；`PickUIEntityWorld` 射线拾取与视觉一致 |

**日志要点**：记录「3D UI 渲染器/着色器选型」「深度整合与渲染段组织口径（与场景整合计划书）」「3D 文本方案」「透明排序规则」「射线拾取求交验证」「双后端与性能数据」。

#### E6.7 VK 后续扩展清单（2026-12-25 已全部完成）

> 现状更新：编辑器已编入 `imgui_impl_vulkan` 并可 `--api=vulkan` 启动（默认仍 GL）；VK 3D UI（160B push constant + `u_UvRect`、alpha 混合、深度写关、LEQUAL、`DrawMeshUV`）已在编辑器 3D 视图（`demo_ui_world3d.scene`）验收，交换链重建与预览缓存生命周期已收尾。以下为原待办清单（均已闭环；仅剩可选半透明排序/性能优化）。

> 现状：引擎/运行时支持启动期 GL/VK 切换；**编辑器一期强制 OpenGL、`imgui_impl_vulkan` 未编入（M5）——即“编辑器整体不实现 VK”**。GL 侧 E6.1–E6.6 已完成；VK ui 着色器源码与 `ui.*.spv` 已就绪。

待办（VK）：

1.  编辑器编入 `imgui_impl_vulkan` + 放开 `--api`（M5）。
2.  VK 3D UI 管线：alpha 混合 + 深度写关 + 深度测试（LEQUAL）。
3.  VK `DrawMeshUV` 逐字形子 UV（push constant 加 `u_UvRect` / 改 descriptor；现走基类默认忽略 uv → 文本采整图不可用）。
4.  `VKShader` 增加 UI push constant 布局（160B）并校验设备 `maxPushConstantsSize≥160`；随后重编 `ui.*.spv`。
5.  需要 `api=Vulkan` 的运行宿主（或恢复 `shell/`）调用 `RenderUIWorld3D` 做 VK 实机验收（当前无）。
6.  VK 下 2D/3D/UI 全链路与 3D UI 透视/遮挡/文本 双后端验收。

## 8.4 工程一致性检查单（在 §5 基础上，P2 每个 PR 追加）

1.  新组件一律在 `GuiComponents::RegisterGuiComponents()` 单点 `SceneSerializer::Register<T>()`；`GuiDrawers` 绘制器与移除桥成对登记，`PropertyRegistry::RegisterBuiltinDrawers()` 追加调用。
2.  两个 `vcxproj`（`GSEngine` / `GSEngineEditor`）+ 对应 `.filters` 都要登记新文件；漏登记只在链接期才报。
3.  新资源字段走「path + `AssetRef`」，同步扩展 `SceneTextureBinder::NeedsRebind/BindEntity` 与 `ComponentFieldCommand` 回填白名单、`InspectorPanel` 提交回填；`framework/gui` 内**不得读文件、不得查窗口**。
4.  组件不持 `Entity*`、不缓存兄弟组件指针；跨实体引用用 `EntityId` + 世代校验或每帧 `Get`。
5.  运行时状态（过渡进度、裁剪矩形、测量缓存、滚动偏移、弹层展开态）一律**不入 JSON**；两次 `SaveToString` 逐字节稳定；新枚举缺省对旧档兼容、未知值回落 + WARN 一次。
6.  新增布局能力只走 `UpdateLayout → LayoutRecursive → Arrange*` 全量重算，**不引入脏标记 / 不依赖 `Component::Update`**（编辑态不跑 Update）。
7.  **裁剪重构（E3.1）必须先跑绿 M1–M3 的 969 项 UI 回归基线**（215 + 262 + 492）再合入；`UIScrollRect` 既有行为不得回退。
8.  `framework/gui` 及新特性不 include imgui/SDL/GL/VK，不跨引用老 `framework/ui`（交叉 include 恒为 0）。
9.  `/std:c++20` `/utf-8`，局部变量不遮蔽成员（`/we4458`）；`SubmitQuad` 等形参命名避免遮蔽。
10.  每完成一个 E 子项即在 `log/新增UI系统.md` 追加「构建 + 无头单测 + 编辑器自动化 + 截图核对」四段验证数据。

## 8.5 风险表（P2）

| 风险 | 影响 | 缓解 |
| --- | --- | --- |
| SpriteSwap 每态纹理回填遗漏 / 引用了已释放纹理 | 按钮某状态变纯色或空白 | 缺态回退 normal；纹理由 `ResourceManager` 持有、组件只借稳定指针；`ReloadAllTextures` 热重载路径覆盖每态纹理 |
| ContentSizeFitter 与 LayoutGroup 互相驱动 | 每帧抖动 / 尺寸发散 | 规定 fitter 只改自身尺寸、同实体禁共用 LayoutGroup；运行时检测并 WARN 禁用其一 |
| 裁剪重构破坏 M3 滚动/嵌套/命中裁剪 | 滚动区内容漏出或命中错位 | 保留 969 项回归基线；先加 `UIRectMask` 复用同一 clipper 再切换 `UIScrollRect` 内部实现；分两步提交 |
| Outline/Shadow 文本多次绘制 | 大量文本 + 8 向描边时 CPU/顶点暴涨 | 限制方向数、给 Inspector 用提示、必要时按实体开关；仅在确需时使用 |
| 真 3D UI 与「2D 恒在 3D 之上」深度口径冲突 | 遮挡错误：UI 该被挡却没挡 / 被误挡 | 与《场景整合方案计划书》先定渲染段与深度复用口径；E6.4 专项；E5 阶段先明确不含 3D 遮挡 |
| UI 着色器双后端（GL/VK）差异 | 某后端不显示/花屏/深度错 | `ShaderLibrary` 统一注册双套着色器；E6.7 双后端早验；沿用现有双后端抽象 |
| 3D 文本方案成熟度 | 文本位置/字号/清晰度错乱或性能差 | 复用现有字形度量，只换 3D 输出通道；保留 2D 文本路径并回归 M1–M3；字体图集沿用 `LinearMinify` |
| 透明 UI 排序伪影 | UI 与半透明物体穿插错乱 | 明确透明排序规则（不透明先/透明后、按画布整体排序）；必要时限制半透明复杂度 |
| 真 3D UI 性能（每画布批次/三角形/字形） | 掉帧 | 图集合并、按画布/纹理合批、性能预算与压测（E6.7） |
| 世界空间 UI 被当 Overlay 编辑，运行却不可见 | 用户困惑「编辑器能看运行看不到」当 bug | 文档 + Inspector 明确「WorldSpace 需相机渲染；编辑器可见≠运行可见」；新建 WorldSpace 画布给提示 |
| WorldSpace 画布变换/拾取（2D 逆变换与 3D 射线）不一致 | 点选偏移、拖拽错位 | E5 正逆共用同一函数；E6 用射线-平面求交并单测；旋转画布指针转局部坐标 |
| 世界相机为空 / 未接线 / 非等比缩放 | 世界 UI 不显示、崩溃或文本变形 | 相机为空不画+WARN；宿主必须传相机；非等比缩放给 WARN/建议等比 |
| Dropdown 弹层层序 / 外部点击收起 | 点穿、遮挡错误、收不起来 | 模板式实现，popup 独立高层；`UISystem` 暴露「点击落在 UI 外/其它实体」只读信息；点外部收起走同一事件路由 |
| 目标实体引用（SpriteSwap / Dropdown）跨重载失效 | 悬挂引用 / 视觉错乱 | 存 `EntityId` + 世代校验；场景重载/停止播放统一 `UISystem::Reset()` + 绑定重建 |

## 8.6 里程碑总览（P2）

| 里程碑 | 交付 | 预估规模 | 风险 |
| --- | --- | --- | --- |
| P2-E1 | 过渡系统（ColorTint/SpriteSwap/Tween）+ 编辑器 | 改 `UIInteractive/UIButton`，新增枚举；编辑器 1–2 文件 | 低 |
| P2-E2 | GridLayoutGroup + ContentSizeFitter + 测量接口 | 新增 ~2 组件 + 测量接口；编辑器 drawer/菜单 | 中（测量契约、抖动规避） |
| P2-E3 | UIRectMask 裁剪组件化 + Outline/Shadow | 裁剪重构 1 处 + 新增 `UGraphicEffect` 及 2 实现 | 中（裁剪回归） |
| P2-E4（可选） | Dropdown（模板式）+ 数据序列化 + 外部点击收起 | 新增 1 复合组件 + 模板创建；UISystem 小扩展 | 中（层序/收起） |
| P2-E5（必做前置） | World Space 接入骨架：数据模型 / 世界相机输入 / 编辑器集成 / 拾取入口 / 运行时接线 | 改 `UIRoot`/`RenderUI` 接口 + 场景视图/拾取接入 | 中（跨模块接线） |
| P2-E6（必做） | 真 3D World Space：3D UI 批渲染 + UI 着色器(GL/VK) + 3D 文本 + 深度遮挡 + 射线拾取 | 新增 UI 3D 批 + 着色器 + 文本 3D 通道 + 深度整合 | 高（大工程/跨模块/双后端） |

**推荐顺序（按当前刚需）**：**E5（World Space 接入骨架，必做前置）→ E6（真 3D，必做）** 为 World Space 主线，优先推进；E1/E2/E3 可与主线并行或随后（均「加法 + 既有管线挂钩」低风险）；E4 按需。E6 涉及 3D 管线 / 深度整合 / 双后端，需与《场景整合方案计划书》先对齐深度口径并按里程碑评审。

## 8.7 关键步骤日志与迭代验证约定

-   **每步记录**：每个 E 子项实现后在 `log/新增UI系统.md` 追加：①本步目标与文件清单；②关键设计决定/偏离；③`build_engine.py` 与 `build_editor.py` 的源文件数/warning 数；④新增无头测试 `GuiP2*` 断言数；⑤编辑器自动化脚本（沿用 `x64/m1_obj/` 的「Win32 输入注入 + GDI 截图 + 日志/像素断言」方式）通过项与截图路径；⑥已知限制。
-   **回归基线**：任何里程碑都必须让 M1–M3 的 **969 项** UI 断言保持全绿（`215 + 262 + 492`）；P2 新增断言追加，不回退旧断言。E3（裁剪重构）与 E5/E6（World Space 渲染）额外要求「Overlay 旧场景逐像素不变」的对照截图；E6 还要求 GL/VK 双后端各跑一遍编辑器验收。
-   **commit 粒度**：一个里程碑一次或按 E 子项拆分；提交信息前缀 `feat(ui):`（代码）/`docs(log):`（文档），与项目既有提交风格一致。
-   **完成定义（DoD）**：代码 0 warning + 无头断言全绿 + 编辑器自动化通过 + 截图人工核对 + 文档（本方案书 + 日志）同步更新，方视为该里程碑完成。

* * *

> 本方案为 §4 后续扩展的详细落地计划，与 `log/新增UI系统.md` 的实施记录配套使用：本文件定义「要做什么、为什么这么分、边界在哪」，日志文件定义「实际怎么做的、验证数据」。两者互为索引，后续迭代以本文件 §8.4 检查单与 §8.7 约定为准。

* * *

## 9\. P2 实施状态总览与后续清单（2026-12-24）

### 9.1 已完成（实施记录见 `log/引擎优化.md` 对应小节）

-   **P2-E1 交互过渡**：`ColorTint / SpriteSwap / Tween`（`UIInteractive` + `GuiRender` + `SceneTextureBinder` + Inspector）；构建 + 序列化断言通过。
-   **P2-E2 布局增强**：`UIGridLayout`（约束/单元格/对齐）+ `UIContentSizeFitter`（测量接口贯通 `TextRenderer`）；构建 + 布局断言通过。
-   **P2-E3 视觉装饰/裁剪**：`UIRectMask`（矩形裁剪组件化，复用 clipper）+ `UIShadow/UIOutline`（`UGraphicEffect` CPU 偏移重绘）；构建 + 裁剪断言通过。
-   **P2-E5 / E6 World Space（GL 侧）**：E5 接入骨架；E6.1 图像 3D（透视/共享深度遮挡，实机通过）/ E6.2 3D 文本 / E6.4 深度细化 / E6.5 射线-平面拾取 / E6.6 编辑器 3D 选框。
-   **编辑器 Vulkan 接入**：`--api=gl|vulkan|auto`（默认 GL，启动期切换）；编辑器 ImGui 支持 GL/VK；VK 下场景 2D/3D/UI + ImGui 全链路、场景视图 FBO 纹理预览正常；低耦合（引擎侧可选 `IVulkanInterop`、`ImGuiBackend` 后端分支，核心接口未污染）。

### 9.2 未做 / 后续（登记）

-   **P2-E4 Dropdown（模板式）**：可选，按需再做。
-   **E6.7 VK 3D UI**：✅ 已完成（2026-12-25）——`VKShaderKind::UI` 160B push constant（含 `u_UvRect`）、`VKRenderer3D` UI 管线（alpha 混合 / 深度写关 / LEQUAL）、`DrawMeshUV`、`vk/ui.*.spv` 重编；编辑器 VK 3D 视图 `demo_ui_world3d.scene` 实机截图核对（世界文本/叠加文本正向清晰，与 GL 一致），交换链重建/预览缓存校验错误清零。剩余仅可选半透明排序与性能合批优化。

### 9.3 已知限制（登记）

-   `SpriteSwap/Tween` 仅作用于本实体自身 `UIImage`（跨实体 target 图未做）。
-   纯色 `DrawQuad` 在 Z 旋转下不随之旋转（轴对齐）。
-   3D 世界 UI 文本逐字形 `DrawMesh` 未合批（字形多时 draw call 偏高）；VK 文本子 UV 未实现。
-   World Space 在 **2D 视图**为平面投影（不计真实 3D）；3D 拖动/Gizmo 未做（3D 视图可点选+选框，拖动仍在 2D 视图）。
-   引擎无半透明 3D 网格；透明 UI 与 3D 排序以“UI 在 3D 之后绘制 + 共享深度”为准。

### 9.4 索引

-   逐里程碑实施记录（含验证数据/限制/后续）：`log/引擎优化.md`。
-   深度口径演进：`docs/场景整合方案计划书.md` §8。