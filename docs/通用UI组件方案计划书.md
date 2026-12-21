# GSEngine 通用 UI 组件系统 · 详细方案计划书

> 状态：定稿待实施 ｜ 关联文档：`log/添加通用UI组件.md`（实施时创建，逐轮记录）
> 目标工程：`GSEngine`（静态库，新增 `src/framework/gui/`）+ `GSEngineEditor`（编辑器集成）
> 参照系：Unity uGUI（`com.unity.ugui` 手册），取其架构，砍其成熟期复杂度。

---

## 1. 目标与范围

### 1.1 一句话目标

在 ECS 场景里以**组件**形式实现一套锚点布局 + 合批渲染 + 事件路由的通用 UI，
能在编辑器场景中像 Unity 那样「右键 → UI → Canvas/Button/Text…」创建、Inspector 编辑、存进 `.scene` 文件、播放模式下可交互。

### 1.2 范围边界

**做**：
- 布局：锚点式矩形（`UILayout`）、参考分辨率适配（`UIRoot`）、横纵布局组（`UIStackLayout`）；
- 绘制：纯色/贴图/九宫格（`UIImage`）、文本（`UIText`，BMFont 管线）；
- 交互：点击（`UIButton`）、开关与互斥组（`UIToggle`/`UIToggleGroup`）、滑条（`UISlider`）、滚动容器（`UIScrollRect`）；
- 输入路由：命中测试、hover/press/focus 状态机、UI 吞事件查询；
- 编辑器：创建菜单、Inspector 绘制器、场景视图 rect 选框与播放模式输入、序列化往返。

**不做**（明确排除，防止范围蔓延）：
- Canvas 三种 Render Mode / World Space UI / 多 Canvas 合批策略；
- Mask 模板测试、Outline/Shadow、GridLayoutGroup、ContentSizeFitter、Dropdown；
- sprite swap / animation 式按钮过渡（只做颜色过渡）；
- 与老 `src/framework/ui/`（UIElement 树）的任何共享——**零依赖、零资源共享**，老 UI 不改动。

### 1.3 三条总判断

1. **UI 即组件，不建第二套体系**：一切类型都是 `Component` 子类，走现成的
   `Scene::Update → Entity::Update → Component::Update(owner, dt)` 驱动、
   `SceneSerializer::Register<T>` 序列化、`PropertyRegistry::RegisterDrawer<T>` 编辑链路。
   不新增 System 调度器、不改 `Entity`/`Component` 基类。
2. **渲染复用 SpriteBatch，不碰 GPU 层**：UI 元素只产「四边形 + uv + color」提交给
   `IRenderer2D`（`DrawSprite`/`DrawQuad` + `AllocateOrderRange`），排序、合批、双后端全部白嫖。
   代价是基础版只支持轴对齐矩形绘制（不支持 UI 旋转），换取零渲染层改动。
3. **framework 不碰资源**：纹理与字体以「路径 + 非拥有指针」存储（与 `SpriteRenderer.texturePath/texture`
   同一约定），由宿主（编辑器 / 游戏 Layer）在场景加载后回填。UI 模块可以脱离文件系统进行单测。

---

## 2. 总体架构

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
- **UI 子树识别**以 `UILayout` 组件为准（有 UILayout 的实体参与 UI 布局/绘制/命中），
  `UIRoot` 只是"这棵 UI 树的渲染与适配参数"持有者。一个场景可以有多个 UIRoot（HUD、对话框各一棵）。
- 组件判兄弟一律 `owner.Get<T>()` 现查，不存指针（遵守 Component 两条铁律）。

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

---

## 3. 序列化格式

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
- `UILayout.offset` 用 `[left, top, right, bottom]`（相对锚框四边），stretch 与定点两种用法一套字段表达，避免 Unity 的 anchoredPosition/sizeDelta 双套语义；
- 运行时状态（hover/pressed/focus/脏标记/指针缓存/回填的纹理指针）**一律不进 JSON**；
- `UIButton.onClick` 本期存空占位（回调由代码注册，同 Animator.onEventFrame 的模式），不做字符串反射。

---

## 4. 里程碑与实施步骤

### M1 布局 + 渲染 + 编辑器静态创建（核心里程碑）

| 步骤 | 内容 | 注意点 |
|---|---|---|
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
|---|---|---|
| 4.12 | `UISystem`：帧输入快照（鼠标 UI 空间位置/按下/松开）、命中链（深度优先逆序找最上层 UGraphic 所属交互实体）、hover/press/focus 状态 | 「只路由不翻译」：UISystem 不读 InputAction 配置文件，宿主喂原始值；键盘焦点用栈（模态压栈），与老 UIManager 的哲学一致但代码独立 |
| 4.13 | `UIButton`：normal/highlighted/pressed/disabled 颜色块 + `onClick` 回调；`UIToggle`/`UIToggleGroup`：勾选视觉（用 UIImage 子实体或自绘对勾框）+ `onValueChanged(bool)` | 状态机放交互基类，颜色三件套序列化；ToggleGroup 通过 `Get<UIToggleGroup>()` 于父实体——同 Unity 语义；**按下与松开必须在同一元素才触发 click**（Unity 语义，防止滑出误触） |
| 4.14 | `UISlider`：轨道+填充两块 quad，拖动改 value，`onValueChanged(float)` | 拖动中的值变化**不**在每帧 Update 里改实体结构，防组件重入；精度显示交 Inspector，值本身 float |
| 4.15 | 事件接线：`EditorLayer::OnEvent` 播放模式下先喂 `UISystem::HandleEvent`，被消费的事件吞掉；暴露 `IsPointerOverUI()` 供游戏层做世界输入门控 | 沿用编辑器既有「输入门控」心智：ImGui 捕获 → UI 捕获 → 世界的三级顺序，ImGui 优先不变；停止播放回滚快照时 `UISystem::Reset()` 清 hover/focus（防悬空指针，老 UI M6.4 的教训） |
| 4.16 | 验收 | 播放模式：按钮点击变暗并触发日志；Toggle 组互斥；滑条拖动 60fps 无跳变；指针悬 UI 上时世界输入被吞；停止播放后状态干净 |

### M3 排版容器与编辑器体验完善

| 步骤 | 内容 | 注意点 |
|---|---|---|
| 4.17 | `UIStackLayout`：direction(v/h)、spacing、padding、childAlignment；Update 里按子序重排 UILayout 的定点锚 offset | 只重排「子为固定尺寸」的情形；被排子的 offset 会被布局覆写——Inspector 给出「由布局组控制」灰显提示，避免用户手改后困惑 |
| 4.18 | `UIScrollRect`：content rect 夹取 + 拖拽/滚轮偏移 + `RenderUI` 时逐 quad CPU 矩形裁剪（实现 RectMask2D 语义） | 裁剪在提交前把 quad 与视口 rect 求交、重算 uv——纯 CPU，不需要模板测试；内容超屏才裁，早退保持合批 |
| 4.19 | 场景视图 UI 编辑增强：rect 边框常显（仅 UI 实体）、拖拽改 UILayout offset（一次拖拽=一条撤销，走 ComponentFieldCommand）、rect 精确拾取 | 拖拽改的是 offset 不是 Transform.position——两控件在 Inspector 同步显示；播放模式禁止任何 UI 编辑（对齐现有「允许看禁止改」） |
| 4.20 | 默认主题资产：`assets/textures/gui/` 一套中性九宫格（按钮底/面板/滑条轨道），`UIRoot` 可选 defaultTexture | 自绘 8–16px 九宫格或用 CC0 图集（登记来源）；UI 模块**代码零硬编码资源路径**，缺纹理时回退纯色 quad 保证空工程可跑 |
| 4.21 | 验收 | 用 StackLayout 排一列 6 个按钮无需手对坐标；ScrollRect 装 20 行文本可拖拽滚动且滚出区被裁；层级拖拽改父对 UI 子树生效且撤销一步还原 |

### M4（登记不做，留扩展位）

Grid 布局、World-space UI、Mask 模板测试、文本自动缩放(ContentSizeFitter)、按钮 sprite-swap 过渡、数据绑定。
扩展点已在架构预留：UGraphic 加子类不改基类；UISystem 换命中实现不改组件；`RegisterGuiComponents` 单点注册。

---

## 5. 工程一致性检查单（每个 PR 过一遍）

1. 新文件同时登记 `GSEngine.vcxproj` + `.filters`（编辑器文件另进 `GSEngineEditor.vcxproj`）；
2. `/std:c++20` `/utf-8`，局部变量不得遮蔽成员（/we4458 直接报错）；
3. 组件不持有 `Entity*`、不缓存兄弟组件指针；
4. 序列化只存参数，运行时状态不进 JSON；两次 Save 输出逐字节稳定；
5. framework 层不 include imgui/SDL 头、不直接读文件（纹理/字体走「path+回填」）；
6. `editor/core/` 不得 include imgui——GuiDrawers 归 `editor/ui/`；
7. 每个里程碑在 `log/添加通用UI组件.md` 追加实施记录（对齐既有 log 体例）；
8. 老 `framework/ui/` 与新 `framework/gui/` 相互 include 数量恒为 0（防未来"顺手复用"）。

## 6. 风险表

| 风险 | 影响 | 缓解 |
|---|---|---|
| 三套坐标空间（世界中心原点 / UI 左上原点 / 编辑器 FBO）换算写散 | 差一两个像素的疑难错位，遍布绘制与命中 | 换算函数集中在 GuiRender/UISystem 各一处，M1.4.1 起单测钉死；UI 命中与绘制共用同一 `WorldRect` 出口 |
| SpriteBatch 排序键含 y 中心，UI 叠放顺序被 y 打乱 | 子盖父、后建盖先建不一致 | 每元素独立申请 order 区间（AllocateOrderRange 语义保证后申请的必压先申请的） |
| 播放模式快照回滚后 UISystem 持旧指针 | use-after-free（老 UI M6.4 同款） | 回滚钩子强制 `Reset()`；UISystem 每帧 BeginFrame 重解析命中，不跨帧缓存实体指针 |
| 字体子集缺字 | 界面出现方块/漏排 | 生成管线带覆盖率报告（对一级字库断言 100%）；缺字显式占框 + WARN 一次 |
| 编辑器视口尺寸随窗口变化触发全树重布局 | 拖窗口时卡顿 | 布局脏仅在视口比例实际变化时置位；match 模式用单一 scale 标量，重算 O(节点数) 且节点数百级 |
| UI 实体误挂 SpriteRenderer 或反向嵌套 | 双重绘制/布局脱节 | RenderUI 与 Scene::Render 按组件类型互斥渲染；编辑器对「UILayout+SpriteRenderer 共存」给 WARN，不做硬禁 |

## 7. 里程碑总览

| 里程碑 | 交付 | 预估规模 |
|---|---|---|
| M1 | 布局+绘制+序列化+编辑器静态创建（4 组件 + 字体管线） | 新增 ~10 文件，引擎既有文件改动 2 处（SceneSerializer.cpp + vcxproj） |
| M2 | 输入路由 + 3 交互组件 + 播放模式接线 | 新增 ~5 文件，编辑器改动 2 文件 |
| M3 | Stack/Scroll + 场景视图 rect 编辑 + 默认主题 | 新增 ~3 文件，编辑器改动 2 文件 |
