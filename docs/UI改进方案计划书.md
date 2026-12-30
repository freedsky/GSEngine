# GSEngine UI 改进 · 详细实施计划书（P3：Canvas 三渲染模式收敛）

> 状态：定稿待实施 ｜ 关联文档：`docs/通用UI组件方案计划书.md`（§8 P2-E5/E6 已落地部分）、`docs/场景整合方案计划书.md`（§8 深度与拾取口径）、`log/新增UI系统.md`（实施记录续此文件）
> 目标工程：`GSEngine`（`src/framework/gui/`，C++20）+ `GSEngineEditor`（`editor/`）
> 参照系：Unity uGUI `com.unity.ugui` 手册 Canvas 章节，三模式语义逐条对齐。
> 命名说明：既有里程碑 M1–M4 / P2-E1…E6 已占用，本计划书统一编号 **P3-E1 … P3-E4**。

* * *

## 1. 背景与现状盘点

### 1.1 一句话目标

把引擎的 Canvas（`UIRoot`）三种渲染模式**收敛成完整可用**：修复 World Space 画布在播放态收不到输入的功能缺口，补齐 Screen Space-Camera 渲染路径，并对齐 Unity 的编辑器创建/切换体验——全程遵守「只做加法、宿主注入、framework 零资源零窗口」的既有分层铁律。

### 1.2 Unity 行为基准（官方 Canvas 文档口径）

| 模式 | 渲染语义 | 遮挡 | 尺寸语义 | 事件相机 |
| --- | --- | --- | --- | --- |
| Screen Space - Overlay | 不经任何相机直接铺屏绘制，无相机也照画，恒在最上 | 不遮挡任何 3D 内容 | 自动缩放铺满屏幕，随分辨率重适配 | 恒为屏幕像素 |
| Screen Space - Camera | 画布"钉"在指定 Render Camera 前方 `planeDistance` 的平面上 | 比平面更近的 3D 物体遮挡 UI | 始终重缩放到精确填满该相机视锥，**屏幕观感大小不随距离变化** | Render Camera |
| World Space | 画布就是场景中一块平面，Transform 任意摆放/旋转/缩放 | 场景物体可从其前/中/后穿过（深度） | 尺寸由 RectTransform 决定，**屏幕大小随相机视角与距离变化（近大远小）** | Event Camera |

**关键澄清（与用户痛点直接相关）**：Unity 中"切到 3D 视图后 UI 进了世界"并非视图切换导致——Canvas 的行为只由 `Render Mode` 决定，与 Scene 视图 2D/3D 切换无关。Overlay 的 HUD 在 Unity 3D 视图里同样贴屏悬浮。要"UI 在世界坐标里近大远小"，就是把 Canvas 设成 **World Space**。本计划书以"三模式各自语义正确"为验收基准，而非"3D 模式下 UI 自动离开屏幕"。

### 1.3 引擎现状与缺口

已落地（P2-E5/E6，GL+VK 双后端验收）：`UIRootRenderMode{Overlay, ScreenSpaceCamera, WorldSpace}` 枚举与序列化识别；WorldSpace 真 3D 渲染（`RenderUIWorld3D`，共享深度、可被 3D 遮挡）；编辑器 3D 视图射线-平面拾取（`PickUIEntityWorld3D`，`ScenePicking.h:286`）；样例 `assets/scenes/demo_ui_world3d.scene`。

| # | 缺口 | 位置（证据） | 性质 |
| --- | --- | --- | --- |
| G1 | **运行时输入路由只认 Overlay**：`UpdatePointerAndHits → CollectUIHits(tree, pointerPx)` 仅做「屏幕像素 ÷ rootScale」换算，从不调用世界拾取。WorldSpace 画布上的 Button/Toggle/Slider 播放态收不到 hover/press/drag/click | `src/framework/gui/UISystem.cpp:83-99`、`src/framework/gui/GuiTree.cpp:100` | **功能缺陷（最高优先）** |
| G2 | **ScreenSpaceCamera 仅有枚举**：渲染分支只判 `== WorldSpace`，其余全走 Overlay；`targetCamera`/`planeDistance` 字段不存在；Inspector Combo 只有两项可选 | `src/framework/gui/GuiRender.cpp:928`、`UIRoot.h:28-31`（注释自认）、`editor/ui/GuiDrawers.cpp:501` | 三模式缺一 |
| G3 | 编辑器无模式选择入口：创建 Canvas 恒 Overlay，切模式后画布摆位/提示缺失 | `editor/ui/HierarchyPanel.cpp`（创建菜单） | 体验 |
| G4 | 世界输入源不可得：屏幕→世界射线的反投影只存在于编辑器侧（`MakeCameraRay`），framework/gui 无法复用 | `editor/core/ScenePicking.h:146-170` | 架构缺口（G1 的前置） |
| G5 | 跨画布无显式排序层（无 `sortOrder`），层序只能靠实体创建序 | `GuiTree.cpp:60`（roots 按创建序） | 收敛项 |

> 说明：`docs/场景整合方案计划书.md` §8 已写明目标拾取序「Overlay UI 优先；3D 模式下 WorldSpace UI 与 3D 实体按世界射线共同求最近命中」，属"文档已定、代码未跟上"，本计划书 P3-E1 即兑现已批准口径，不是新开设计。

* * *

## 2. 设计原则与架构接缝（低耦合、高扩展的落点）

沿用《通用UI组件方案计划书》§8.0 总原则（只做加法不改地基 / 不碰 GPU 层 / framework 零资源依赖 / 序列化只存参数 / 扩展点优先），本阶段补充四条：

1. **相机数学归位 render 层**：屏幕→射线反投影是纯投影数学，应下沉为 `Camera3D::ScreenPointToRay`，编辑器、GUI、物理查询共用；杜绝再出现"拾取数学长在 editor 里、framework 够不着"的倒挂（G4 根因）。
2. **宿主注入而非反向查询**：`UISystem` 新增"世界指针源"注入接口，宿主每帧喂当前相机（`Camera3D*`/`Camera2D*`，可空）；`framework/gui` 依旧不 include imgui/SDL/GL/VK、不查窗口、不认识 `Camera` 组件——只借 `render/Camera3D.h` 的纯数学类（依赖方向 framework/gui → render 已存在，`GuiRender.h` 现 include `render/Camera2D.h`，同层扩展不违纪）。
3. **命中解析单一真相**：按 `renderMode` 分派的拾取逻辑只写在 `GuiRender`/`GuiTree` 一处（与渲染共用 `canvasWorld`/`worldPlane` 同一出口），`UISystem` 只消费"命中链 + 指针在该画布 UI 空间的局部坐标"，禁止把 renderMode 判断散进事件状态机。渲染与命中永远互逆于同一变换（E5 已立的规矩，P3 沿用）。
4. **模式差异封装在画布解算层**：ScreenSpaceCamera 实现为"每帧自动贴到目标相机前方并按视锥重缩放的 WorldSpace 特例"（Unity 定义如此），复用 E6 全链路（3D 批渲染 / 深度遮挡 / 射线拾取 / 双后端），新增代码集中在 `UIRoot` 字段 + `ApplyLayout` 一个分支，**不新建第三条渲染管线**。

**接缝总表**：

| 接缝 | 现状 | P3 扩展方式 | 后续同类需求如何接入 |
| --- | --- | --- | --- |
| 投影数学 | `MakeCameraRay` 长在 `editor/core/ScenePicking.h:146` | 下沉 `render/Camera3D::ScreenPointToRay(pixel, viewport)`，编辑器改为薄转发 | 物理射线查询、点击穿透判定直接复用 |
| UISystem 输入源 | `BeginFrame(viewport)` 只有像素视口 | 增 `SetWorldPointerSource(cam3d, cam2d)`（空 = 现状 Overlay-only 行为） | 新输入后端（触屏/手柄光标）仍只喂像素+相机，路由不改 |
| 命中收集 | `CollectUIHits(tree, px, hits)` 隐含 Overlay | 增统一入口：按 root 分派 → 输出 `(EntityId, uiLocalPoint)` 链 | 未来新 renderMode 只在此加一个分派分支 |
| 画布解算 | `GuiRender.cpp:519-525` 判 `== WorldSpace` | 分支改 `!= Overlay`；SS-Camera 在 `ApplyLayout` 解算 `canvasWorld/perUnit` | 新"跟随型画布"（如贴脸 VR 面板）同样只加解算分支 |
| 宿主接线 | 编辑器段序 `SceneViewPanel::RenderScene`（`:808-942`）已含 WorldSpace UI 3D 段（`:914`） | 播放态在 `HandleEvent` 前注入当前视图相机 | 游戏宿主按同一协议注入游戏相机 |
| 组件注册/绘制器 | `GuiComponents.cpp` 单点注册、`GuiDrawers.cpp` 集中绘制器 | SS-Camera 复用 `UIRoot` 类型，无新组件；Combo 补第三项 + 两个新字段控件 | —— |

**明确不做**（登记扩展位，防范围蔓延）：

- **多相机合成器**（Unity 每相机 clearFlags/viewport rect/depth 分遍渲染）：引擎现为宿主手工排段序、单主相机（`Camera::FindActive` + priority），上合成器代价远超本需求；SS-Camera 语义限定为"绑定 `Camera::FindActive` 语义下的目标相机"，文档写明。
- GPU stencil Mask、透视下逐元素旋转（pivot 参与布局）：维持 P2 结论。
- 世界 UI 被 3D 遮挡时的"点击穿透禁用"：拾取暂不看遮挡（与编辑器现行为一致），登记 E4 可选增强。

* * *

## 3. 里程碑与实施步骤

### P3-E1 运行时世界拾取接入（修 G1+G4，必做，一切的前提）

**目标**：播放态下 WorldSpace 画布完整可交互（hover/press/drag/click/scroll），命中序符合《场景整合方案计划书》§8 口径（Overlay 优先，其次世界 UI 射线），Overlay 旧行为逐像素不变、969 项回归基线全绿。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E1.1 | `render/Camera3D.h/.cpp` 新增 `ScreenPointToRay(pixel, viewportExtent) → {origin, dir}`：像素（左上原点 y 向下，与 `UISystem` 指针口径一致）→ NDC → 用 `GetInverseViewProjection`（无则加）反投影两深度点求方向；透视/正交统一处理 | 数学直接从 `ScenePicking.h:146` 的 `MakeCameraRay` 迁移（该函数已验证可用），**只搬不改**；GL 约定 NDC 与 VK 修正无关——这是纯数学层，VK 的 Y 翻转修正在 `VKRenderer3D` 着色器侧，勿混入；无头单测：中心像素得正向射线、四角射线与手算逆矩阵一致、ortho 射线 origin 在近平面 |
| E1.2 | `ScenePicking.h` 的 `MakeCameraRay` 改为薄转发 `camera.ScreenPointToRay`，删编辑器侧重复实现 | 编辑器既有断言（网格/相机图标/世界 UI 点选）必须全绿后才算迁移完成；`editor/core/` 不得 include imgui 的红线不变 |
| E1.3 | `UISystem` 增注入接口：`struct UiWorldPointerSource { const Camera3D* camera3d = nullptr; const Camera2D* camera2d = nullptr; };`（两者互斥，按编辑器当前视图由宿主择一传）+ `SetWorldPointerSource(...)`；`BeginFrame` 后生效，`Reset()` 清空 | 指针为非拥有借用（当帧有效），UISystem **不得跨帧缓存**；不传/传空 = 完全维持现状 Overlay 路径，保证未接线宿主（如老游戏层）零行为变化 |
| E1.4 | `GuiRender`/`GuiTree` 新增统一命中入口（如 `CollectUIHitsUnified(tree, pointerPx, source, outChain)`）：逐 root 按 `renderMode` 分派——Overlay：现有 `pointerPx / rootScale`；WorldSpace：`camera3d` 有值走射线-平面求交（复用 `GuiRender.cpp:1110-1149` 的平面构建），`camera2d` 有值走 `ScreenToWorld` 逆变换（复用 `GuiRender.cpp:1087`）；输出命中链 + 每命中点在该画布的 **UI 局部坐标** | 射线与画布平面平行/背向 → 不命中不报错；命中序：Overlay 链整体压在世界链之上（对齐编辑器 `PickEntityAt` 现行序）；**渲染与拾取必须共用 `worldPlane`/`canvasWorld` 同一解算出口**，禁止二次构建变换 |
| E1.5 | `UpdatePointerAndHits`（`UISystem.cpp:83`）改调统一入口；`MakeContext` 适配：按下实体属 WorldSpace 画布时 `ctx.pointer` 用 E1.4 的 UI 局部坐标（不再 `px/rootScale`），`OnPointerDrag` 的拖拽增量同理走局部坐标 | 这是交互组件（`UISlider` 拖动、`UIScrollRect` 滚动）在 3D 视角下坐标系的唯一换算点，漏改会造成"看着能点、拖起来跳变"；停止播放 `Reset()` 已清 hover/press 的既有逻辑不变（防悬空） |
| E1.6 | 宿主接线（编辑器播放态）：`SceneViewPanel::RenderScene`/事件路径在 `UISystem::HandleEvent` 前注入当前视图相机（3D 视图传 `m_Camera3D`，2D 视图传 `m_Camera`）+ FBO 尺寸（已有 `BeginFrame` 口径） | 注入点只有一处、随视图模式自动切换；编辑态（未播放）**不注入**——编辑态选中逻辑走 `PickEntityAt` 现链，与运行时路由互不干扰 |
| E1.7 | `IsPointerOverUI()` 语义自然扩展：命中链含世界 UI 即为 true，世界输入门控随之生效 | 与 M2 既有「ImGui 捕获 → UI 捕获 → 世界」三级门控顺序兼容，不改门控代码本身 |
| E1.8 | 验收 | ①播放态 3D 视图：`demo_ui_world3d.scene` 画布上按钮 hover 变色、按下变暗、click 触发、滑条可拖、`UIScrollRect` 可滚；②2D 视图同画布交互正常；③鼠标悬世界 UI 上时相机轨道拖拽/世界输入被吞；④Overlay 场景（HUD 全套）逐像素不变、`SaveToString` 两遍逐字节稳定；⑤969 项 UI 回归基线全绿 + 新增 `GuiP3E1*` 射线互逆/命中序断言；⑥GL/VK 双后端各跑一遍 | 

**日志要点**（`log/新增UI系统.md` 续记）：E1.1 记录反投影像素口径与 NDC 约定；E1.4 记录统一命中的分派树与坐标出口复用情况；E1.8 记录双后端实测截图。

### P3-E2 编辑器创建入口与模式切换体验（修 G3，可与 E1 并行）

**目标**：像 Unity 一样在建 Canvas 时选模式，切模式有正确摆位与提示；不新增任何渲染/布局逻辑。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E2.1 | `HierarchyPanel` 创建菜单拆两项：「UI ▸ Canvas (Overlay)」（现行为，默认）与「UI ▸ Canvas (World Space)」 | 两者均走一次 `SceneStructureCommand`（一步撤销整棵），"无 UIRoot 时自动补建"逻辑保持 |
| E2.2 | World Space 创建摆位：置于当前视图中心、默认 `worldScale`，3D 视图下朝向与 `m_Camera3D` 朝向一致（正对相机）；2D 视图下 rot=0 | 位置/旋转写的是画布实体 `Transform`（唯一真相，E5 铁律），不新增"创建时快照"字段 |
| E2.3 | Inspector `renderMode` Combo 切换语义：Overlay ↔ WorldSpace 互切即时重解算布局；切到 Overlay 时若实体有非零世界变换——**不强制归零**（引擎与 Unity 不同：本引擎 Overlay 不消费 Transform），Inspector 灰字提示「Overlay 模式下 Transform 不参与渲染」 | 切换是纯字段编辑，走现成 `ComponentFieldCommand` 撤销；`screenSpaceCamera` 选项此阶段**先不加**（E3.5 随功能一起出现，避免"可选但无效"） |
| E2.4 | Inspector 语义提示：WorldSpace 画布固定提示「需相机渲染才在游戏内可见；编辑器场景视图始终可见可编辑」（对齐 Unity Event Camera 心智与 P2 风险表预案） | 纯绘制层文案，零逻辑 |
| E2.5 | 验收 | 菜单两步建两种画布；撤销一步还原；切换模式后重开场景序列化正确；旧场景打开视觉零变化 |

**日志要点**：记录创建摆位的相机朝向换算来源、切模式提示文案定稿。

### P3-E3 Screen Space-Camera 落地（修 G2，依赖 E1 拾取链 + E6 渲染链）

**目标**：第三模式按 Unity 语义可用——画布钉在目标相机前方 `planeDistance`，自动按视锥重缩放（屏幕观感大小恒定），比平面近的 3D 物体遮挡 UI；实现为 WorldSpace 的"跟随特例"，渲染/拾取/双后端全复用。

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E3.1 | `UIRoot` 新增两字段：`EntityId targetCamera{}`（0 = 自动取 `Camera::FindActive`）、`float planeDistance = 5.0f`（须 > 0，非法值钳到默认 + WARN 一次）；`ToJson/FromJson` 增量；运行时解算结果不入 JSON | 组件**不持相机指针**（铁律）；旧档缺字段默认 `(0, 5.0)`，且旧档 `renderMode` 恒非 SS-Camera，天然无行为变化；两次 Save 逐字节稳定断言 |
| E3.2 | `ApplyLayout`（`GuiRender.cpp:519` 区域）加第三分支：目标相机世界位姿 × `translate(0,0,-planeDistance)` 得 `canvasWorld`；`perUnit = 视锥高(planeDistance) / referenceResolution.y`，其中视锥高 = `2d·tan(fovY/2)`（透视）或 `2·orthoSize`（正交），宽按视口比例自洽 → 画布精确铺满视锥 | 相机位姿来源：宿主注入（与 E1.3 同源，避免 GuiRender 读 `Camera` 组件破坏分层——由宿主每帧把目标相机的 `Camera3D` 快照喂给渲染入口）；**画布忽略自身 `Transform` 的旋转/位置**（跟随相机是唯一语义，Inspector 提示），scale 仍乘（允许整体放大缩小 UI 内容密度） |
| E3.3 | 渲染分派：`GuiRender.cpp:928` 的 `== WorldSpace` 放宽为 `!= Overlay`；SS-Camera 画布进 `RenderUIWorld3D` 同一 3D 段（`SceneViewPanel.cpp:914` 段序不动，共享深度→遮挡自动成立） | 目标相机无效/被禁用 → 该 root 不画 + WARN 一次（对齐 E5.3「世界相机为空不画」语义，不崩不黑屏）；每帧重解算在"全量重算"模型下成本 O(节点数)，与 Overlay 视口变化同路径，可接受 |
| E3.4 | 拾取自动获得：E1.4 统一命中入口对 `renderMode != Overlay` 一律按 `canvasWorld` 射线求交，SS-Camera 无需新代码；编辑器选框（`DrawUIEditOverlays` 投影路径）同理覆盖 | 回归重点在"画布每帧跟着相机走"时命中与渲染用的是**同一帧**的 canvasWorld——若解算发生在渲染段而事件在渲染前，需把 canvasWorld 解算提到 `UpdateLayout` 内统一产出（单一真相） |
| E3.5 | Inspector：Combo 补第三项 `screenSpaceCamera`；新增 `targetCamera` 实体选择器（复用「使用所选」按钮机制）与 `planeDistance` 滑条；提示「画布每帧跟随目标相机，自身 Transform 位姿不参与」 | 存了已删除实体 id 的悬挂引用：`Find` 判空 → 回落 `Camera::FindActive` → 再无则不画 + WARN 一次 |
| E3.6 | 新样例场景 `assets/scenes/demo_ui_sscam.scene`：SS-Camera 画布 + 一个比 planeDistance 更近的立方体 + 一个更远的立方体 | 样例即验收夹具，对齐 `demo_ui_world3d.scene` 的做法 |
| E3.7 | 验收 | ①推进相机 UI 屏幕大小不变（视锥重缩放生效）、拉远同样不变——与 WorldSpace 的近大远小形成对照组；②近处立方体正确遮挡 UI、远处被 UI 挡（深度）；③按钮/滑条播放态交互正常（E1 链复用）；④切回 Overlay/WorldSpace 旧场景逐像素不变；⑤GL/VK 双后端一致；⑥969 项基线 + `GuiP3E3*` 新断言（视锥重缩放数学、平面距离钳制、悬挂相机引用回落）全绿 |

**日志要点**：记录"SS-Camera = WorldSpace 跟随特例"的最终解算公式与相机快照注入协议、遮挡实测截图、与 Unity 行为的差异登记（无多相机合成、Event Camera 恒为 Render Camera）。

### P3-E4 收敛与扩展位（可选，按需排期，不阻塞 E1–E3）

| 步骤 | 内容 | 需要注意的点 |
| --- | --- | --- |
| E4.1 | 跨画布显式排序：`UIRoot::sortOrder`（i32，默认 0，序列化）；根遍历按 `(sortOrder, 创建序)` 排——2D 段压进 layer/order，3D 段按提交序 + 深度共同决定 | 对齐 Unity Canvas.sortingOrder 心智；缺省 0 对旧档零影响 |
| E4.2 | 3D 视图 WorldSpace 画布 Gizmo 拖动/旋转（现登记限制 9.3：仅可点选+选框） | 改的仍是实体 `Transform`；SS-Camera 画布禁用位姿 Gizmo（跟随语义） |
| E4.3 | `UIRectMask`/`UIScrollRect` 裁剪在 `RenderUIWorld3D` 路径的补齐（A9：CPU 矩形裁剪在 3D 路径失效） | 透视下裁剪框是四边形——若 CPU 轴对齐近似观感不可接受，登记为 stencil 扩展位，不强做 |
| E4.4 | 非等比缩放画布的拾取/渲染一致性（A7 强制等比 `perUnit` 的已知风险） | 至少给 Inspector WARN；彻底修复需把 perUnit 拆双轴并同步改逆变换 |

* * *

## 4. 序列化格式增量

沿用 scene v1，不 bump version。`UIRoot` 组件 JSON 增量（仅 SS-Camera 用到新键；WorldSpace/Overlay 场景输出不变）：

```json
{ "type": "UIRoot",
  "reference": [1280,720], "scaleMode": "constantPixel", "match": 0.5,
  "renderMode": "screenSpaceCamera",
  "worldScale": 0.5,
  "targetCamera": 3,
  "planeDistance": 5.0 }
```

约定：`targetCamera` 存实体 id（0=自动主相机）；运行时解算出的 `canvasWorld`、跟随用的相机快照、每态进度等一律不入 JSON；未知 `renderMode` 字符串维持"回落 Overlay + WARN 一次"。

* * *

## 5. 工程一致性检查单（本阶段每个 PR 追加，§8.4 十条基础上）

1. 本阶段**无新增组件类型**（P3-E3 只是 `UIRoot` 加字段），`GuiComponents`/`PropertyRegistry` 注册点不动；若有新增测试文件，两个 vcxproj/filters 照常登记。
2. `framework/gui` 新增 include 只允许 `render/Camera3D.h`（纯数学，与既有 `render/Camera2D.h` 同层）；imgui/SDL/GL/VK/文件 IO/窗口查询仍为 0。
3. `Camera3D::ScreenPointToRay` 必须同时被编辑器 `MakeCameraRay` 转发复用——**不允许出现两份反投影实现**。
4. 命中链输出必须带 UI 局部坐标；任何新代码不得在 `UISystem` 内直接判 `renderMode`（分派只活在 GuiRender/GuiTree）。
5. SS-Camera 的相机位姿走宿主注入快照，`framework/gui` 不 include `framework/Camera.h` 的组件头去现查场景相机。
6. 新字段缺省 = 旧行为；旧场景重载 `SaveToString` 两遍逐字节相等断言入回归。
7. 每子步完成后在 `log/新增UI系统.md` 追加「构建 + 无头单测 + 编辑器自动化 + 截图核对」四段验证数据；回归基线 969 项 + P2 断言不得回退。

## 6. 风险表（P3）

| 风险 | 影响 | 缓解 |
| --- | --- | --- |
| 像素口径不一致（编辑器 FBO 像素 / 窗口逻辑像素 / NDC y 方向）混用致拾取偏移 | 点选差几十像素，难排查 | E1.1 起在函数注释钉死「输入 = BeginFrame 同款视口像素（左上原点 y 向下）」；`MapWindowToViewport` 仍是唯一窗口→FBO 换算点；射线-画布正逆变换加互逆单测 |
| 渲染段在事件段之后，SS-Camera/跟随导致命中用旧 canvasWorld | 拖动相机时点击差一帧，偶发错位 | canvasWorld 解算统一放 `UpdateLayout` 产出（渲染与拾取读同一份），E3.4 专项断言 |
| 注入相机指针悬垂（播放回滚/场景切换帧序） | 崩溃或误命中 | 借用指针每帧 `BeginFrame` 重设、`Reset()` 清空；UI 每事件重解析命中、不跨帧缓存（既有 UISystem 设计如此） |
| Overlay 与 WorldSpace 混排时命中序歧义（同屏都命中） | 该点 HUD 却点了世界 UI（或反之） | 钉死「Overlay 链整体优先」单一规则（对齐编辑器 `PickEntityAt` 与 Unity 屏幕遮挡直觉），写进 E1.4 注释与单测 |
| `Camera::FindActive` 无相机时 SS-Camera 画布消失 | 用户当 bug 报 | 回落编辑器兜底相机（3D 视图恒有），运行时不画 + WARN 一次；Inspector 提示「该模式需要相机」 |
| 深度遮挡 + alpha 混合下 UI 与半透明 3D 穿插伪影 | 视觉瑕疵 | 沿用 E6.4 已定排序规则（UI 透明批次后画、深度写关 LEQUAL）；P3 不重开该议题 |
| 每帧相机跟随重解算全量布局 | 大画布掉帧 | 与视口缩放重排同成本路径（节点数百级 O(n)）；若实测超标再引入缓存，P3 不做脏标记（铁律 6） |
| VK 后端反投影 Y 翻转差异 | VK 下拾取镜像错位 | 反投影纯 GL 约定数学，VK NDC 修正只在投影提交侧（既有 `VKRenderer3D` 一处）；E1.8/E3.7 双后端验收兜底 |

## 7. 里程碑总览与推荐顺序

| 里程碑 | 交付 | 预估改动面 | 风险 |
| --- | --- | --- | --- |
| P3-E1 | 运行时世界拾取（反投影下沉 + 统一命中 + 宿主接线） | `render/Camera3D`、`UISystem`、`GuiRender/GuiTree`、`SceneViewPanel`、`ScenePicking` 各一处；无新组件 | 中（跨层接线、像素口径） |
| P3-E2 | 创建菜单双模式 + 切模式提示 | 编辑器 2–3 文件 | 低 |
| P3-E3 | Screen Space-Camera 完整落地（序列化/解算/渲染/拾取/Inspector/样例） | `UIRoot` 字段、`GuiRender` 两分支、Inspector、新样例场景 | 中（重缩放数学、帧序一致性） |
| P3-E4 | sortOrder / 3D Gizmo / 3D 裁剪补齐（可选） | 分散小改 | 低–中 |

**推荐顺序**：**E1 → E3**（WorldSpace 交互可用 + 三模式补齐是主线）；E2 与 E1 并行（纯编辑器体验）；E4 按需。**完成定义（DoD）**同 §8.7：构建 0 warning + 969 项基线全绿 + 新增断言全绿 + 编辑器自动化 + GL/VK 截图人工核对 + 本文件与 log 同步更新。

* * *

> 与既有文档的关系：本计划书是《通用UI组件方案计划书》§8.1.1「三模式复审」的**收尾篇**——E5/E6 交付了 WorldSpace，P3 交付"三模式语义齐活 + 运行时交互闭环"。实施记录续写 `log/新增UI系统.md`；若 E3 与《场景整合方案计划书》的相机/段序口径有出入，以该文档 §8 先例为准先对齐再动工。
