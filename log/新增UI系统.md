# 会话日志：新增 UI 系统（现引擎/编辑器之上）

> 本文件记录「在现引擎与编辑器基础上实现通用 UI 组件系统（framework/gui + 编辑器集成）」的开发过程，供后续迭代查阅。
> 方案依据：`docs/通用UI组件方案计划书.md`（2026-12-21 审查）。
> **当前状态：M2 完成（引擎/编辑器构建 0 warning + 无头单测 262 项通过 + 编辑器真机交互验收 24/24 通过与截图核对）；待开始 M3。**

| 项目 | 内容 |
| --- | --- |
| 操作时间 | 2026-12-21 起 |
| 操作类型 | 方案审查 → M1 布局/渲染/静态创建 → M2 交互与输入路由 → M3 排版容器与编辑器体验 → 验收 |
| 基线提交 | `d69285d` chore: 将 Shell 宿主移出解决方案并停止入库 |
| 依据文档 | `docs/通用UI组件方案计划书.md` |
| 涉及主干 | 新增 `src/framework/gui/`（命名空间 `gs::gui`）+ `editor/ui/GuiDrawers.*`；引擎既有文件仅 `SceneSerializer.cpp`（注册一行）与 `GSEngine.vcxproj/.filters`、`GSEngineEditor.vcxproj/.filters` |
| 目标 | ECS 组件化 UI：锚点布局 + SpriteBatch 合批绘制 + 输入路由；编辑器右键创建、Inspector 编辑、场景视图可见可选、`.scene` 序列化往返、播放模式可交互 |

---

## 0. 方案审查结论（2026-12-21）

**总体结论：方案可实施，与当前代码库基本一致；有若干需要实施时修正/确认的细节（见 0.2）。**

### 0.1 与源码核对一致的部分

| 方案假设 | 源码核对 | 结论 |
| --- | --- | --- |
| 组件走现成 `Component` / `Entity::Get<T>` / `Scene::Update` | `src/framework/Component.h`、`Entity.h`（不持 `Entity*`、不缓存兄弟指针）；`Scene::Update` 顺序：RefreshTransforms → 实体 Update → 延迟销毁 | ✅ |
| `UILayout` 等新组件可默认构造、`ToJson/FromJson` 自描述 | `Component` 虚接口；`component_detail` 工具；`SceneSerializer::Register<T>()` + `RegisterBuiltinComponents()` 集中注册 | ✅ |
| 序列化不 bump version，未知组件跳过 | `SceneSerializer.cpp:312` 已有未知组件 WARN 跳过；`SaveToString` 按 `order` 排序保证两次输出稳定 | ✅ |
| 合批走 `IRenderer2D` | `Renderer2D.h`：`DrawSprite`（含 uv 子矩形）、`DrawQuad`、`AllocateOrderRange`；排序键 `layer|order|textureSlot|y|sequence`，后申请的 order 必压住先申请的 | ✅ |
| 文本走 `foundation/TextRenderer` | `Measure`/`Draw` 现成；`TextStyle.layer` 逐字形使用；order 区间由 `AllocateOrderRange` 分配 | ✅（但有细节见 0.2-3） |
| 纹理/字体「path + 非拥有指针」，宿主回填 | `SpriteRenderer.texturePath/texture`、`SceneTextureBinder::Bind`、`ResourceManager::LoadTexture` 同一约定 | ✅ |
| 编辑器属性链 | `PropertyRegistry::RegisterDrawer<T>` / `RegisterRemove<T>`，`RegisterBuiltinDrawers()` 末尾可挂 `RegisterGuiDrawers()`；`ComponentFieldCommand` 逐字段 diff 入撤销栈 | ✅ |
| 编辑器创建实体走撤销 | `SceneStructureCommand` 整场景 JSON 快照；`EditorActions` 中已有 `CreateEmptyEntity/CreateSpriteEntity` 套路可照抄 | ✅ |
| 播放模式回滚会重载场景 | `PlayModeController::Stop` → `SceneSerializer::LoadFromString` + `SceneTextureBinder::Bind`；实体组件全部重建 | ✅（需挂 `UISystem::Reset()`） |
| 方案约定「framework 不碰资源」与既有分层 | `render` 不读文件、`foundation` 可用 assets；`editor/core` 不含 imgui | ✅ |
| 老 `framework/ui/` 零依赖 | 新目录 `framework/gui/` 与之无交叉 | ✅ |

### 0.2 审查发现的偏差 / 需要实施时注意的点

1. **坐标空间描述有误**：方案 4.1 写「引擎世界坐标是中心原点 y 向下（Camera2D）」，实际 `Camera2D.h` 明确为**原点左上、x 向右、y 向下**（SceneView 初始视角世界 (0,0) 即画面左上角）。转换本身更简单，但**必须明确**：UI 渲染使用独立的屏幕空间相机（由视口尺寸决定），不能跟随场景相机平移/缩放；否则编辑器平移/缩放画面或游戏相机跟随角色时 HUD 会跟着跑。`RenderUI` 需要接收视口尺寸并自建/传入 screen-space 相机（编辑器传 FBO 尺寸，符合方案 4.3 的「不能查窗口」）。
2. **布局调度不能依赖 `Update`**：编辑态不调 `Scene::Update`（`SceneViewPanel::RenderScene` 只调 `RefreshTransforms`），且 `Scene::Update` 按 SlotMap 顺序遍历而非层级顺序；同时 Inspector 直接写组件公开字段，无 dirty 通知。建议：以 `GuiRect` 纯函数为核心，`RenderUI`/命中查询时自根向下做一次全量布局重算（节点数百级开销可忽略，天然无脏标记漏置问题），或加显式版本戳；`UILayout::Update` 仅保留给播放态交互状态。方案 4.2 的「惰性 WorldRect」与 4.3 的「UIRoot::Update 调度」二者取一即可，取前者/全量重算更稳。
3. **字体与文本细节**：
   - 仓库现有 `assets/fonts/yahei16.fnt`（16px、4565 字形、二值 smooth=0）+ `NotoSansSC-Regular.otf` + OFL 许可；`tools/` 下**没有** BMFont/子集生成工具链。
   - `TextStyle` 注释说 scale 只支持整数倍，实现里是任意 float 缩放；方案示例 `size: 20` 配 16px 字体 = 1.25 倍，NEAREST 采样会笔画粗细不均。建议 `UIText.size` 定义为「相对字体原始像素的字号」，M1 默认用 `yahei16.fnt` 或提供离线生成脚本产出所需字号；若非整数缩放可接受则明确之。
   - 缺字形：现有 `TextRenderer` 对空字形只按半字号前进、不画占框。方案要求的「□ 占框 + WARN 一次」需在 `UIText/GuiRender` 侧补画占位 quad（可读 `FontData::Get`），或小改 `TextRenderer`（属于对引擎既有文件的额外改动，需登记）。
4. **图层冲突**：方案默认 UI `layer=100`，但 `SpriteRenderer.layer` 可取 0–255，游戏/场景精灵可能占用 100+。建议 UI 使用专用高档 layer（如 200–250 区间或 UIRoot 配置），编辑器选中框维持 255 在最上。
5. **场景视图集成**：`SceneViewPanel::RenderScene` 当前在一个 `BeginScene/EndScene` 段内跑 `Scene::Render + DrawSelectionOverlay`。UI 需在独立段（自带 screen-space 相机）绘制，UI 选中框也应在该段（或换算后）绘制，而非沿用世界相机 OBB 框。
6. **九宫格素材排期**：M1 验收（4.11）要求「面板九宫格」，但默认主题资产排在 M3（4.20）。需在 M1 先产出最小九宫格贴图（或临时程序生成图），M3 再补正式主题。
7. **测试载体**：仓库内无测试工程（旧单测已随抽取移出），历史验证是在 `x64/m1_obj/` 下用脚本 + 独立 test exe。`GuiRect` 单测按同一方式新建脚本/测试源，或并入编辑器冒烟脚本。
8. **UI 实体 `active=false` 语义**：`Scene::Update` 跳过禁用实体，但子节点仍会被驱动。需明确「禁用 UI 实体是否隐藏整棵 UI 子树」（建议与 Unity 一致：跳过整棵子树渲染/命中），并在 RenderUI/UISystem 实现。
9. **结构变更使 UI 状态失效**：撤销/重做/重载通过 `SceneStructureCommand` 整场景重载，`UISystem` 不得跨帧缓存实体指针；停止播放（`PlayModeController::Stop` 调用处）需 `UISystem::Reset()`。方案已识别的风险，实施时落实在 `EditorLayer`/`EditorActions` 的停止路径。
10. **日志文件名**：方案写 `log/添加通用UI组件.md`；按本轮要求使用 `log/新增UI系统.md`（本文件）。

---

## 1. 实施计划（里程碑）

按方案书 M1 → M2 → M3 推进，每阶段完成后构建（`GSEngine` 静态库 + `GSEngineEditor`）并验收，在本文件追加记录。

### M1 布局 + 渲染 + 编辑器静态创建
- 4.1 `src/framework/gui/GuiRect.h`：锚点纯函数 `ResolveRect`（UI 空间左上原点），先写测试。
- 4.2 `UILayout`：序列化字段 + 自根向下布局解析（沿 Transform 父链找父 UILayout，跳过非 UI 分组实体）。
- 4.3 `UIRoot`：参考分辨率/scaleMode/视口缩放；视口由 `UISystem::BeginFrame` 注入。
- 4.4 `UGraphic` 基类 + `GuiRender::RenderUI`：DFS 父先子后；`UIImage` 纯色/贴图/九宫格（9 quad）；每元素 `AllocateOrderRange`。
- 4.5 `UIText`：接入 `TextRenderer`，`gui::FontRegistry::Bind(scene)` 路径回填。
- 4.6 字体资产：先用现有 `yahei16.fnt` 或补充离线子集生成脚本；保留 OFL 许可；缺字占框策略。
- 4.7 注册链：`SceneSerializer::RegisterBuiltinComponents()` 追加 `RegisterGuiComponents()`；两个 vcxproj/filters 登记新文件。
- 4.8 编辑器 `editor/ui/GuiDrawers.*`：UIRoot/UILayout/UIImage/UIText 绘制器 + 移除桥；`RegisterBuiltinDrawers()` 追加调用。
- 4.9 `HierarchyPanel` 右键「UI ▸ Canvas/Image/Text/空 UI 节点」，走 `SceneStructureCommand`，无 UIRoot 自动补建。
- 4.10 `SceneViewPanel`：`Scene::Render` 后调用 `RenderUI`（独立 screen-space 段，FBO 尺寸注入）+ UI 选中 rect 框；编辑态强制 normal 视觉。
- 4.11 验收：静态 HUD（分数文本 + 血条底 + 九宫格面板）保存→重开视觉一致；`SaveToString` 两次逐字节一致；GuiRect 单测覆盖 corner/stretch/中心锚。

### M2 交互与输入路由
- 4.12 `UISystem`：帧输入快照、命中链（DFS 逆序最上层交互实体）、hover/press/focus；每帧重解析，不跨帧缓存指针。
- 4.13 `UIButton` / `UIToggle` + `UIToggleGroup`：状态色、回调；按下与松开同一元素才 click。
- 4.14 `UISlider`：轨道+填充，拖动改值，`onValueChanged(float)`。
- 4.15 事件接线：`EditorLayer::OnEvent` 播放态先喂 `UISystem::HandleEvent`，暴露 `IsPointerOverUI()`；停止播放/结构重载 `UISystem::Reset()`。
- 4.16 验收：按钮点击日志、Toggle 互斥、滑条拖动无跳变、UI 上指针吞世界输入、停播状态干净。

### M3 排版容器与编辑器体验完善
- 4.17 `UIStackLayout`：横/纵排布 + spacing/padding/alignment；Inspector 提示由布局组接管。
- 4.18 `UIScrollRect`：拖拽/滚轮偏移 + CPU 矩形裁剪（quad 与视口求交重算 uv）。
- 4.19 场景视图：UI rect 常显边框、拖拽改 UILayout.offset（一次拖拽一条 `ComponentFieldCommand`）、rect 精确拾取；播放模式禁编辑。
- 4.20 默认主题资产：`assets/textures/gui/` 九宫格（按钮/面板/滑轨），缺纹理回退纯色。
- 4.21 验收：StackLayout 排 6 按钮、ScrollRect 20 行可滚动且被裁、层级改父对 UI 子树生效且撤销一步还原。

---

## 2. 实施记录

### 2.1 M1：布局 + 渲染 + 编辑器静态创建（2026-12-21 完成）

**结论：M1 全部条目完成并验收。** `GSEngine.lib`（90/90 源文件、0 warning）与 `GSEngineEditor.exe`（25/25 源文件、0 warning）均直接以 MSVC 14.52 编译链接通过；新增无头测试 `GuiM1Test.exe` 215 项断言全部通过；编辑器真机加载 9 实体 UI 示例场景截图验证静态 HUD、九宫格、多行中文、Inspector 绘制、UI 选中框与相机独立性。

#### 2.1.1 新增/修改文件

| 类别 | 文件 | 说明 |
| --- | --- | --- |
| 字体工具 | `tools/bake_bmfont.py` | 离线 BMFont 烘焙脚本（PIL/FreeType）：ASCII + GB2312 1~9 区符号 + 一级汉字 + 常用标点/符号补集 + `□` 占位；固定排序/打包保证可复现 |
| 通用字体 | `assets/fonts/gui/noto16.fnt` / `noto16.png` | 由 `NotoSansSC-Regular.otf`（OFL-1.1）烘焙：**4536 字形**（4534 位图）、2048×1024 单页图集、16px、lineHeight=24、smooth=1；同目录 `OFL-NotoSansSC.txt` 保留许可 |
| 九宫格示例 | `assets/textures/gui/panel9.png` | 64×64 圆角面板，M1 验收用最小九宫格素材（M3 再补正式主题） |
| 引擎 GUI（`framework/gui`） | `GuiRect.h` | 纯函数锚点布局：`ResolveRect`（按轴区分定点/拉伸）、`FixedOffset`/`StretchOffset`、锚点归一化；pivot 仅保留字段不参与矩形换算 |
| | `UIRoot.h/.cpp` | `UIRootScaleMode`（constantPixel / matchWidthOrHeight）+ `ResolveScale`（对数插值）/`ResolveCanvasRect`；JSON `reference/scaleMode/match` |
| | `UILayout.h/.cpp` | 锚点/偏移/pivot 序列化 + 运行时 `worldRect/rootScale/layoutValid`（不序列化）+ `Resolve` |
| | `UGraphic.h/.cpp` | 可视元素抽象基类：`color`、`Draw(ctx, rect)`、color JSON |
| | `UIImage.h/.cpp` | 纯色回退 / 整图贴图 / 九宫格（边框 clamp、目标过小压缩角、最多 9 quad、order 连续）；JSON `texture/sliced/border/color` |
| | `UIText.h/.cpp` | 接 `TextRenderer`：`size/font.PixelSize` 换算 scale、矩形宽度换行、左/中/右对齐；缺字替换为 `U+25A1` 并只 WARN 一次；无效 UTF-8/`\r` 清洗；JSON `text/font/size/align/color` |
| | `GuiRender.h/.cpp` | `kDefaultUILayer=200`；`GuiRenderContext`（提交 quad / 字体绑定缓存）；`MakeCanvasCamera(vp, scale)`；`UpdateLayout` 全量自顶向下遍历（跳过非 UI 分组透传、嵌套 UIRoot 截断、active=false 时整棵子树不渲染、不读取 Transform 位置）；`RenderUI` 每个 UIRoot 独立 BeginScene/EndScene 段 |
| | `UISystem.h/.cpp` | `BeginFrame(viewport)` / `Reset()` / `Viewport()`；宿主注入视口，framework 不查窗口 |
| | `GuiComponents.h/.cpp` | `RegisterGuiComponents()` 注册 4 个具体组件到 SceneSerializer |
| 引擎既有文件 | `src/foundation/ResourceManager.h/.cpp` | 新增 `LoadFont`（缓存稳定 `FontData*`、失败不缓存、日志去重）、`FontCount()`、`Clear` 释放字体 |
| | `src/framework/SceneSerializer.cpp` | `RegisterBuiltinComponents()` 追加 `gui::RegisterGuiComponents()` |
| 编辑器 core | `editor/core/EditorActions.h/.cpp` | 新增 `kDefaultUIFontPath="fonts/gui/noto16.fnt"`、`UIElementKind`、`CreateUIElement`：Canvas（UIRoot+铺满 UILayout）；Image（中心定点 160×64）；Text（左上 240×32、默认字体、对齐左）；空节点（铺满）；无 UIRoot 时同一撤销事务内自动补建 Canvas；选择新实体并 `SceneTextureBinder::BindEntity` |
| | `editor/core/SceneTextureBinder.cpp` | 回填 `UIImage.texture`（空路径清空、失败 WARN）与 `UIText.font/fontTexture`（`LoadFont` + `LoadTexture(PagePath)`） |
| | `editor/core/SceneCommands.cpp` | `ComponentFieldCommand` 回填白名单加入 UIImage/UIText；`SceneStructureCommand::Apply` 调 `UISystem::Reset()` |
| | `editor/core/PlayModeController.cpp` | `Stop` 清 UI 状态（`UISystem::Reset()`） |
| | `editor/core/EditorActions.cpp` | `ResetEditingState` 调 `UISystem::Reset()` |
| 编辑器 UI | `editor/ui/GuiDrawers.h/.cpp` | 4 个组件 Inspector 绘制器（含路径输入本地缓冲、使用所选、纹理缩略图、九宫格/边框、字体/字号/对齐/颜色、运行时解析矩形与缩放显示）+ 移除桥；由 `PropertyRegistry::RegisterBuiltinDrawers()` 调用 |
| | `editor/ui/PropertyRegistry.cpp` | 注册 `RegisterGuiDrawers()` |
| | `editor/ui/InspectorPanel.cpp` | 组件编辑提交后的回填白名单加入 UIImage/UIText |
| | `editor/ui/HierarchyPanel.h/.cpp` | 顶部「＋ UI」弹出菜单 + 右键菜单「UI ▸ Canvas/Image/Text/空 UI 节点」；动作延后到树遍历结束统一执行，右键命中的 UI 实体作为父提示 |
| | `editor/ui/SceneViewPanel.h/.cpp` | 场景渲染后注入 FBO 视口并调用 `RenderUI`（持有 `TextRenderer m_UiText`）；新增 `DrawUISelectionOverlay`：按 `layout.rootScale` 构造屏幕相机绘制 2px 选中框；世界选中框跳过 UI 实体；`Shutdown` 解绑字体并 Reset |
| 工程文件 | `GSEngine.vcxproj/.filters`、`GSEngineEditor.vcxproj/.filters` | 登记全部新增源文件/头文件与过滤器；引擎新文件在 VS 解决方案资源管理器中归入独立嵌套过滤器 `framework\gui`（编辑器绘制器归入 `editor\ui`），已在已打开的 VS 中重新加载解决方案验证可见 |

#### 2.1.2 关键设计决定（相对方案书的落地调整）

1. **通用字体选型**：按本轮要求淘汰 `yahei16.fnt`，选用开源 OFL 字体 **Noto Sans SC**；运行时只加载烘焙后的 `noto16.fnt/.png`（不依赖运行时字体库）。Python `gb2312` 编解码器把 `A1A4/A1AA` 映射为 `U+30FB/U+2015`，导致 `·`(U+00B7) 与 `—`(U+2014) 缺失，烘焙脚本已显式补充常用标点/符号集合（真机截图验证显示正常）。
2. **资源回填不新建 FontRegistry**：方案 4.5 的 `gui::FontRegistry::Bind(scene)` 改为延续项目既有资源契约——文件路径进 JSON、运行时非拥有指针由宿主回填；引擎侧提供 `ResourceManager::LoadFont`，编辑器侧统一在 `SceneTextureBinder` 回填，并在 Inspector 提交 / `ComponentFieldCommand` / 结构命令 / 场景打开 / 停止播放各路径接通。游戏层后续可按同一接口回填。
3. **UI 屏幕空间相机**（参考 Unity UGUI Screen Space - Overlay）：每个 `UIRoot` 在 `RenderUI` 内以 `MakeCanvasCamera(viewport, scale)` 自建临时 `Camera2D`，与场景相机完全无关；宿主只注入视口尺寸。编辑器 FBO 视口测试中场景相机缩放 61% 时 UI 仍按面板像素正确缩放。
4. **布局调度**：不依赖 `Component::Update` 与脏标记；每次 `RenderUI`/`UpdateLayout` 全量自顶向下重算 `worldRect/rootScale`。非 UI 分组节点透传父矩形；嵌套 UIRoot 独立成段，不参与外层布局。
5. **缺字策略**：`UIText` 绘制前把字体没有的码位替换为 `U+25A1`（烘焙集已含）并 WARN 一次，排版宽度不静默错位；非法字节与 `\r` 清洗。
6. **UI 图层**：默认 `kDefaultUILayer=200`，编辑器 UI 选中框沿用 `255`，位于独立 UI 相机段最上方。
7. **已知限制（M1 暂不处理）**：字体图集仍按 `ResourceManager` 默认 `Nearest` 采样，非整数字号缩放时笔画略粗；待后续考虑为 UI 字体纹理提供线性过滤策略。`pivot` 仅序列化/Inspector 保留，暂不参与轴对齐布局。UI 实体暂不可在场景视图直接拾取/拖拽（M3 4.19 排期）。

#### 2.1.3 验证记录

- **构建**：`python x64/m1_obj/build_engine.py` → 90/90 源文件、0 warning，`GSEngine.lib` 链接成功；`python x64/m1_obj/build_editor.py` → 25/25、0 warning，`GSEngineEditor.exe` 链接成功。
- **无头单测**（`x64/m1_obj/gui_m1_test.cpp` + `build_gui_test.py`，链接 `GSEngine.lib`）：**215 项断言通过**，覆盖：
  - `GuiRect`：铺满/内缩/四角与中心定点/混合轴/负尺寸夹 0/逆序锚点归一化；
  - `UIRoot`：constantPixel、matchWidthOrHeight（match 0/0.5/1）缩放与画布矩形、字符串解析；
  - 布局遍历：嵌套 UI 矩形计算、非 UI 分组透传、match 缩放后 rootScale 传播；
  - 序列化：两次 `SaveToString` 逐字节一致、运行时布局字段变化不影响文本、`LoadFromString` 往返文本一致且字段完整、运行时纹理/字体指针不序列化；
  - `UIImage`：整图、九宫格 9 quad/面积守恒/order 递增/目标过小不越界、无纹理纯色回退、空矩形跳过；
  - `UIText`：真实字体加载与缺字回退 `□` uv 对齐、换行、左/中/右对齐、空文本/未绑定字体跳过；
  - `RenderUI`：双 UIRoot 各自独立相机段（zoom/相机中心）、UI 单位 quad 坐标、空视口/无 UIRoot 不绘制；
  - 字体资源：`LoadFont` 字形数 4536、16px、lineHeight 24、face、PagePath、`·`/`—`/`□` 存在、emoji 缺字、缓存同一指针、缺失路径失败不缓存。
- **编辑器真机验收**（`x64/m1_obj/ui_m1_demo.scene`，9 实体：Canvas / TopBar / TopTitle / CenterPanel / CenterLabel / StatusText / CornerBadge / BadgeLabel / ColorBlock）：
  - `GSEngineEditor.exe --open=...` 正常启动加载，日志无 ERROR/WARN，退出码 0；截图 `x64/m1_obj/ui_m1_editor.png` 可见九宫格顶栏/居中按钮/角标、纯色块、多行中文与标点 `—`/`·`；
  - 模拟层级点击：选中 Canvas → UI 选中框覆盖画布且 Inspector 显示 UIRoot/UILayout 及解析矩形/缩放；选中 TopBar → 顶栏选中框贴合、Inspector 显示 UILayout/UIImage（纹理缩略图、九宫格、边框、颜色）；截图 `ui_m1_expand.png` / `ui_m1_select_topbar.png`。
  - 场景相机缩放为 61% 时 UI 仍独立铺满视口，验证屏幕空间相机独立性。

#### 2.1.4 下一步（M2）

- 在 `UISystem` 增加帧输入快照、命中链（DFS 逆序最上层交互实体）、hover/press/focus；实现 `UIButton` / `UIToggle` / `UIToggleGroup` / `UISlider`；播放态事件先经 UI 路由并暴露 `IsPointerOverUI()`，停播/重载清理交互状态。

---

### 2.2 M2：交互与输入路由（2026-12-21 完成）

**结论：M2 全部条目完成并验收。** `GSEngine.lib`（94/94 源文件、0 warning）与 `GSEngineEditor.exe`（25/25 源文件、0 warning）直接以 MSVC 14.52 编译链接通过；新增无头测试 `GuiM2Test.exe` **262 项断言全部通过**；真实编辑器加载 18 实体演示场景走完「播放 → 悬停/按下/点击按钮 → 禁用按钮 → 拖出取消 → 开关互斥 → 滑条拖动 → UI 上滚轮吞掉 → 空白处滚轮缩放 → Shift+F5 停止回滚 → 停播后 UI 不响应」，**24/24 项脚本断言通过**，并人工核对截图；Inspector 选中 `StartButton` / `ToggleGroup` / `Slider` 的 M2 绘制器显示正常。

#### 2.2.1 新增/修改文件

| 类别 | 文件 | 说明 |
| --- | --- | --- |
| 引擎 GUI（`framework/gui`） | `UIInteractive.h/.cpp` | 交互基类（独立于 `UGraphic` 分支）：`interactable` + 常态/悬停/按下/禁用四色；`State()` 每帧由 `UISystem` 的 hover/press 状态按需推导（不把状态写回组件）；`StateColor()`、`StateTint()`（状态色/常态色逐通道比值，0..2 夹取，供叠加在 UGraphic 上乘算）；`DrawVisual` 抽象钩子；JSON `interactable/normalColor/highlightedColor/pressedColor/disabledColor` |
| | `UIButton.h/.cpp` | `onClick` 回调 + JSON `onClick` 占位；`DrawVisual` 仅在无 `UGraphic` 时自绘状态色块，有 UGraphic 时由基类 tint 乘算；点击打印 `UI 交互: 按钮 '<名>' 点击` |
| | `UIToggle.h/.cpp` | `UIToggleGroup`（`allowSwitchOff` 默认 false）+ `UIToggle`（`isOn`、`checkColor`、`onValueChanged`）；自绘：无 UGraphic 画底块+勾选内块（按最短边 28% 内缩），有 UGraphic 只叠加勾选色；互斥组内点亮时先关闭同父其它 Toggle 再回调；不允许全部取消时保持选中并记日志 |
| | `UISlider.h/.cpp` | `value/min/max/fillColor/onValueChanged`；自绘轨道（状态色）+按归一化宽度绘制填充；按下/拖动即时改值并回调，松开时再对齐一次并打印最终值日志；`max<=min` 退化值为 `min`；JSON 读取后夹到范围 |
| | `UISystem.h/.cpp` | 重写为完整输入路由：指针快照/视口注入、命中树 `UiHitTree`（跳过 inactive 整棵子树；嵌套 UIRoot 独立；只有布局有效非空且带 `UGraphic` 或 `UIInteractive` 的节点成为命中面；按渲染 DFS 逆序收集 → 最上层在前）；交互目标解析：取命中链首节点并沿 Transform 父链向上找最近的 `UIInteractive`；press 捕获指针直到松开；按下与松开命中同一元素才触发 click；左键按下/松开/移动捕获/滚轮均返回是否消费；查询 API：`IsPointerOverUI/HasPointerCapture/IsPointerDown/IsHovered/IsPressed/IsFocused/HoveredEntity/PressedEntity/FocusedEntity/PointerPosition/HitChain`；每次事件重算布局/命中并清理失效的 pressed/focus（如实体被禁用/删除）；`Reset()` 清空全部状态 |
| | `GuiRender.h/.cpp` | `GuiRenderContext` 增加 `entity/tint/hasGraphic`；`RenderTree` 对有效布局节点先算 `interactive ? StateTint(id) : (1,1,1,1)`，绘制 `UGraphic` 后调用 `interactive->DrawVisual(...)`；同实体 UGraphic+交互组件可组合（贴图/文本被状态色乘算）；`SubmitQuad` 形参改名 `color` 避免 `/we4458` 遮蔽告警 |
| | `UIImage.cpp` / `UIText.cpp` | 绘制颜色统一乘 `ctx.tint`，使带 UGraphic 的交互元素自动获得悬停/按下/禁用反馈 |
| | `GuiComponents.cpp` | `RegisterGuiComponents()` 追加注册 `UIButton/UIToggle/UIToggleGroup/UISlider` |
| 编辑器 core | `editor/core/EditorActions.h/.cpp` | `UIElementKind` 追加 `Button/Toggle/ToggleGroup/Slider` 及默认创建参数：Button 中心定点 140×44；Toggle 32×32；ToggleGroup 铺满布局；Slider 200×20；均走 `CreateUIElement` 撤销事务与自动补建 Canvas 逻辑 |
| | `editor/core/PlayModeController.cpp` | `Play()` 成功时调用 `UISystem::Reset()`，保证进入播放时交互状态干净 |
| 编辑器 UI | `editor/ui/HierarchyPanel.cpp` | 顶部「＋ UI」与实体右键「UI」子菜单新增 按钮/开关/开关组/滑条，映射到新的 `UIElementKind` |
| | `editor/ui/GuiDrawers.cpp` | 新增 4 个绘制器与移除桥：`UIButton`（当前状态、可交互、四色、回调占位提示）、`UIToggle`（isOn/checkColor/父组提示）、`UIToggleGroup`（allowSwitchOff/互斥语义提示）、`UISlider`（min/max/value 夹取、fillColor、轨道/填充提示）；基类状态由 `UIInteractive::State()` 实时显示 |
| | `editor/ui/SceneViewPanel.h/.cpp` | 记录场景视图图像在 ImGui 中的屏幕矩形并暴露 `MapWindowToViewport/WindowPointInsideImage/LastImageHovered`；FBO 与显示尺寸差一帧时按比例换算；播放态且 `UISystem::IsPointerOverUI()` 时屏蔽滚轮缩放（`uiOwnsWheel`） |
| | `editor/EditorLayer.h/.cpp` | 缓存 ImGui 任意弹窗打开标志与最后一次鼠标窗口坐标；播放态且无模态/弹窗时，把鼠标事件按场景视图映射为视口像素喂给 `UISystem::HandleEvent`：被消费则吞掉；未被消费且指针在场景视图内则放行世界层；窗口失焦时 Reset UI；键盘/文本事件继续遵循 ImGui 捕获优先 |
| 工程文件 | `GSEngine.vcxproj/.filters` | 登记 `UIInteractive/UIButton/UIToggle/UISlider` 新文件与嵌套过滤器 |
| 测试/验收（临时，不入产品） | `x64/m1_obj/gui_m2_test.cpp` + `build_gui_m2_test.py` | 无头测试 262 项：命中链遮挡/目标解析/非交互面板吞事件/同实体组合；按钮状态机、渲染颜色、按下移出取消、移出再回、A 按 B 松；Toggle 互斥回调顺序/allowSwitchOff/独立开关/勾选渲染；滑条按下拖动夹取/不重复回调/松手对齐/浮点精度/退化范围；match 缩放后命中（1.5 倍与像素边界）；双 UIRoot 缩放相机；M2 序列化往返（确定性、运行时回调不写入、容错夹取）；禁用清理陈旧状态、Reset 与空视口忽略 |
| | `x64/m1_obj/ui_m2_demo.scene` | 18 实体演示场景：Canvas/TopBar/标题/面板/StartButton+子标签（验证子节点命中回溯父按钮）/禁用按钮/互斥组 3 个 Toggle（含子标签）/滑条/提示文本 |
| | `x64/m1_obj/ui_m2_editor_verify.py` | 编辑器真机自动化：真实 Win32 输入注入 + GDI 截图 + 日志/像素断言（可重复执行） |

#### 2.2.2 关键设计决定（相对方案书的落地调整）

1. **交互组件与图形组件正交**：`UIInteractive` 不继承 `UGraphic`，而是独立抽象组件，与 `UIImage/UIText` 可自由组合。有 UGraphic 时用 `StateTint()`（状态色/常态色）乘到图形颜色上获得反馈；无 UGraphic 时由 `DrawVisual` 自绘（按钮色块、开关底块+勾选、滑条轨道+填充）。这样既保留了 M1 的所有绘图能力，也避免把按钮卡死为单一图片。
2. **状态只推导不存储**：组件只保存颜色与 `interactable`，hover/press/focus 全部存在 `UISystem` 的 `EntityId` 集合里，按帧重算；渲染与 Inspector 读取 `UIInteractive::State()`。避免序列化运行时状态，也从根上避免撤销/重载后实体重建留下的陈旧状态。
3. **命中链与目标解析**：`CollectHits` 以渲染 DFS 逆序收集所有表面，保证上层先于下层；交互目标只取命中链首节点再沿父链找最近 `UIInteractive`。因此「文本/装饰子节点盖在按钮上」仍可点击父按钮，而后绘制的遮挡层会阻止穿透到下层按钮。命中面只认「有效非空布局 + 有 UGraphic 或 UIInteractive」，无图形的 Canvas/容器不拦截世界输入。
4. **按下/松开同一元素才算 click**：左键按下时记录 pressed/focus 并捕获指针；移动中即使离开按钮，按下态仍保持（`StateTint` 用 pressed），但松开时只有悬停回到同一 pressed 元素才触发 click；捕获期间移动/松开始终被 UI 消费，不会泄露给世界层。
5. **事件优先级链**：`EditorLayer::OnEvent` 保持 ImGui 模态/弹窗/键盘文本捕获最优先；播放态下场景视图图像范围映射到视口像素后先喂 `UISystem`；被 UI 消费（悬停/按下/捕获/滚轮）则返回 true，未消费且在图像内则返回 false 放行世界层。窗口失焦调用 `UISystem::Reset()` 防止悬挂 pressed；`PlayStart`/`PlayStop`/结构重载均清理状态。
6. **滚轮双保险**：`UISystem` 在指针悬停 UI 时消费 `MouseScrolled`；`SceneViewPanel` 同时用 `uiOwnsWheel` 跳过相机缩放，确保即使在 ImGui 仍读取 IO 滚轮的路径下也不会缩放场景相机。
7. **像素取整差异**：真机滑条拖到逻辑 80% 位置得到 0.802，原因是窗口客户区像素取整（视口缩放 0.735 后目标像素偏移约 0.5px），不是跳变；真机断言容差设为 ±0.005，无头测试仍校验精确值。
8. **已知限制 / 后续**：`UISlider` 仅水平方向；`UIButton.onClick`/`UIToggle.onValueChanged`/`UISlider.onValueChanged` 为代码回调（JSON 仅保存 `onClick` 占位字符串）；M2 组件没有需要在 `ComponentFieldCommand` 中回填的运行时指针（无需扩白名单）；M3 将补 StackLayout/ScrollRect/场景视图 UI 拖拽与默认主题。

#### 2.2.3 验证记录

- **构建**：`python x64/m1_obj/build_engine.py` → 94/94 源文件、0 warning，`GSEngine.lib` 链接成功；`python x64/m1_obj/build_editor.py` → 25/25、0 warning，`GSEngineEditor.exe` 链接成功。
- **无头单测**（`x64/m1_obj/gui_m2_test.cpp` + `build_gui_m2_test.py`）：**262 项断言全部通过、0 warning**，日志确认：
  - 按钮点击日志、滑条松手日志（`0.000/33.333/5.000`）、互斥组关闭/开启/保持选中日志、缩放 1.5 倍命中点击、序列化往返加载 5 实体。
- **编辑器真机验收**（`x64/m1_obj/ui_m2_editor_verify.py`，演示场景 `ui_m2_demo.scene`，18 实体；**24/24 项通过**，退出码 0，日志 47 行，0 ERROR/WARN）：
  - F5 进入播放：日志「播放模式: 开始播放（快照 21432 字节）」；按钮常态/悬停/按下采样 RGB 分别为 `(56,117,209) / (66,138,247) / (38,84,167)`，松开后恢复悬停亮度；点击日志「UI 交互: 按钮 'StartButton' 点击」仅在松开后出现一次（截图 `ui_m2_01_play_initial.png`、`02_button_hover.png`、`03_button_pressed.png`、`04_button_clicked.png`）。
  - 禁用按钮点击无日志无反馈；按住按钮拖出到空白处松开不触发第二次 click（验证指针捕获与同元素判定）。
  - 点击 ToggleB：A 关闭 + B 开启；点击 ToggleC 的子标签文本：命中回溯父 Toggle，B 关闭 + C 开启；再次点击 ToggleC：日志「保持选中（互斥组不允许全部取消）」（截图 `ui_m2_06_toggle_b.png`、`07_toggle_c_label.png`、`08_toggle_keep.png`）。
  - 滑条从 50% 按下拖到 80% 松开：仅松手打印一次「滑条 'Slider' 值=0.802（范围 0.000..1.000）」，填充区域像素由轨道色变为填充绿色（截图 `ui_m2_09_slider_dragging.png`、`10_slider_released.png`）。
  - 指针在按钮上滚轮：场景视图前后像素差为 **0**（未缩放）；指针移到右侧空白世界区域滚轮：视口像素差 44165（场景缩放 110%→121%），同时 UI 尺寸/位置保持不变，验证独立屏幕空间相机与输入路由分离（截图 `ui_m2_11~14_wheel_*.png`）。
  - Shift+F5 停止：日志「播放模式: 已停止并还原到播放前快照」；滑条填充恢复 35%、ToggleA 恢复选中、ToggleC 恢复未选中；停播后再点击按钮位置不产生任何 `UI 交互` 日志（截图 `ui_m2_15_stopped.png`、`16_stopped_click.png`）。
  - 编辑态层级展开与 Inspector 选中 `StartButton` / `ToggleGroup` / `Slider`：UIButton（当前状态/可交互/四色/回调提示）、UIToggleGroup（allowSwitchOff/互斥提示）、UISlider（四色/min/max/value/fillColor）绘制正常，场景视图 UI 选中框贴合（截图 `ui_m2_18_inspector_button.png`、`19_inspector_toggle_group.png`、`20_inspector_slider.png`）。
- **用户实机验收（2026-12-21 12:57~13:03，日志 266 行）**：通过，全程 0 ERROR/WARN，正常退出。
  - 18 实体演示场景播放：`StartButton` 点击 4 次；既有互斥组 A/B/C 切换顺序正确；滑条多次拖动松手值记录 `0.443 / 0.490 / 0.818 / 0.614 / 0.543`；中途窗口放大（Framebuffer 重建为 1914x991）后滑条仍准确；Shift+F5 停止恢复 18 实体。
  - 编辑态新建 `ToggleGroup` + 两个 `Toggle`（21 实体），再次播放快照 25260 字节、停止恢复 21 实体；禁用/启用 Toggle 后第二次播放快照 25228 字节、停止恢复 21 实体，验证新 M2 组件创建/快照/回滚链路。
  - 观察记录：新建的 `Toggle` 在两次播放中点击只出现「保持选中（互斥组不允许全部取消）」，没有首次「= 开」日志，说明其进入播放前 `isOn` 已为 true（推测在 Inspector 勾选过）；连续点击同组选中项保持不取消的行为本身符合预期。

#### 2.2.4 下一步（M3）

- 实现 `UIStackLayout`（横/纵排布、spacing/padding/alignment）与 `UIScrollRect`（拖拽/滚轮偏移 + CPU 矩形裁剪）；场景视图支持 UI rect 常显边框、拖拽改 `UILayout.offset`（一条 `ComponentFieldCommand`）与 rect 精确拾取；补默认主题九宫格资产并完成 4.21 验收。

---

### 2.3 M3：布局组 / 滚动区 / 场景编辑与默认主题（2026-12-21 完成自动化验证，待用户实机验收）

**结论：M3 方案书 4.17–4.21 全部条目已完成实现，并通过无头单测与真实编辑器自动化验证，等待用户实机验收。** `GSEngine.lib`（96/96 源文件、0 warning）与 `GSEngineEditor.exe`（25/25 源文件、0 warning）编译链接通过；无头测试 `GuiM3Test.exe` **492 项断言全部通过**；真实编辑器加载 43 实体演示场景完成布局/滚动/编辑/播放/改父/撤销全流程，**44/44 项脚本断言通过**，日志 57 行且 0 ERROR/WARN/Validation。

#### 2.3.1 功能实现

- **`UIStackLayout`（4.17）**：新增布局组组件，序列化字段 `direction`（horizontal/vertical）、`spacing`、`padding`（左/上/右/下）、`childAlignment`（9 宫格对齐）。每帧自上而下布局时，对当前节点的活动且锚点为固定尺寸的直接子节点按主轴方向排布，直接改写子节点 `UILayout.offset.x/y`（保留宽高），并标记 `layoutControlled`；拉伸锚点或嵌套 `UIRoot` 不参与。主轴/交叉轴对齐支持 start/center/end；演示场景 6 个按钮无需手填坐标即自动纵向居中排成列。Inspector 中受布局组控制的 `UILayout` 显示灰色提示「由布局组控制」，其偏移由布局覆盖。
- **`UIScrollRect`（4.18）**：新增滚动区组件，配置字段 `horizontal`、`vertical`、`wheelStep`；运行时计算视口矩形、内容并集矩形、溢出范围 `[minOffset, maxOffset]` 与 `scrollOffset`，越界时夹取。支持鼠标左键在滚动区内拖拽滚动、滚轮按 `wheelStep` 滚动（滚轮事件由 `UISystem` 路由并消费）；滚动时平移子树布局矩形（含嵌套滚动区视口/内容矩形），不修改实体 `UILayout.offset` 与 `Transform.position`。裁剪采用 `GuiClipRenderer` 包装 `IRenderer2D` 的 **CPU 矩形裁剪**（RectMask2D 语义）：按裁剪矩形对轴对齐 sprite 重算位置/尺寸/UV，完全在内原样转发、完全在外丢弃，不启用 stencil；内容未溢出时提前跳过裁剪以保持合批。`UIText` 绘制通过同一裁剪器，文字在滚动区边界外不会漏出；嵌套 `UIRoot` 重新开始独立裁剪栈。
- **场景视图 UI 编辑增强（4.19）**：编辑态对 UI 实体常显矩形边框（普通蓝色细线，选中橙色加粗并随缩放换算像素粗细），仅覆盖 UI，不绘制世界实体；嵌套/滚动裁剪区域的边框也按裁剪范围显示。鼠标左键优先用 `gui::PickUIEntity` 按 UI 逻辑坐标精确拾取最上层 UI 实体（子节点优先于父节点，支持裁剪/滚动视口判断与交互/图形/滚动组件候选），再回落到世界层拾取。编辑态拖拽 UI 实体的 `UILayout` 边框/区域时直接改 `UILayout.offset`（固定轴改 x/y，拉伸轴按反向改 z/w），拖动过程实时写回，松开仅在值变化时压入一条 `ComponentFieldCommand`（一条拖拽 = 一步撤销），不修改 `Transform.position`；被 `UIStackLayout` 控制的子节点只可选中、不可拖动并给出提示日志。播放态隐藏全部 UI 编辑边框且禁止拾取/拖拽/启动拖动，做到「可看不可改」。
- **默认主题资产（4.20）**：`assets/textures/gui/` 增加中性可染色九宫格主题：`panel9.png`（64×64，border 16）、`button9.png`（64×64，border 16）、`slider9.png`（32×32，border 8），由 `tools/gen_ui_theme.py` 程序化绘制生成（Pillow 4× 超采样，原创 CC0/公有领域），来源与使用说明见 `assets/textures/gui/README.md`。`UIRoot.defaultTexture` 作为可选默认主题：本画布内未单独绑定纹理的 `UIImage` 回退使用该纹理；引擎 GUI 模块代码不含任何硬编码资源路径，纹理缺失时统一回退为纯色 quad，并输出明确 WARN。
- **层级面板改父与验收项（4.21）**：层级面板增加搜索框（输入名称过滤并自动展开匹配分支），支持拖拽实体到另一实体行或空白根区域改父；`ReparentEntity` 改父时保持世界位置、刷新变换、记入一条 `SceneStructureCommand`，支持单步撤销；UI 子树随父级整体移动/回滚。演示场景满足：StackPanel 6 按钮自动排成一列；ScrollPanel 20 行文本可拖拽/滚轮滚动并裁剪；Canvas 层级下拖拽 `StackButton 1` 到 `StackTargetCard` 后其余按钮自动上移重排，Ctrl+Z 一步恢复。

#### 2.3.2 新增/修改文件

| 类别 | 文件 | 说明 |
| --- | --- | --- |
| 引擎 GUI（`framework/gui`） | `UIStackLayout.h/.cpp` | 布局组组件与 JSON 读取/写出、方向/对齐枚举解析与显示名、Inspector 友好字段 |
| | `UIScrollRect.h/.cpp` | 滚动区组件：配置字段序列化；运行时视口/内容矩形、滚动范围与夹取、`ScrollBy`/`CanScroll`；不序列化运行时偏移 |
| | `GuiRender.h/.cpp` | M3 布局管线：`ArrangeStack` / `LayoutScroll` / `ApplyClips`；嵌套滚动与裁剪传播；`GuiClipRenderer` CPU 矩形裁剪；`PickUIEntity` 精确拾取；`UIRoot.defaultTexture` 渲染回退 |
| | `UILayout.h/.cpp` | 增加运行时裁剪元数据（是否受裁剪/裁剪矩形）与布局控制标记，不写入场景文件 |
| | `UIRoot.h/.cpp` | 可选 `defaultTexture/defaultTexturePath`，缺失时纯色回退 |
| | `UIText.cpp` | 文本/字形 quad 绘制统一经过裁剪器 |
| | `UISystem.h/.cpp` | 滚动区拖拽/滚轮路由与消费、命中链裁剪/滚动视口检查、滚动日志；播放/停播/结构重载重置状态 |
| | `GuiComponents.cpp` | 注册 `UIStackLayout`、`UIScrollRect` 序列化类型 |
| 编辑器 | `editor/ui/SceneViewPanel.h/.cpp` | UI 常显/选中边框、裁剪边框、播放态隐藏、`PickUIEntity` 优先拾取、拖拽改 `UILayout.offset`、单条 `ComponentFieldCommand` 与日志 |
| | `editor/ui/HierarchyPanel.h/.cpp` | 搜索过滤与自动展开、实体拖拽 payload、行/根区域放置、改父提示 |
| | `editor/core/EditorActions.h/.cpp` | `ReparentEntity` 保持世界位置 + 结构撤销命令 + 改父日志 |
| | `editor/core/SceneCommands.cpp` | `ComponentFieldCommand` 对 UI 组件资源指针即时回填；整场景重载后重置 UI 状态 |
| | `editor/core/SceneTextureBinder.cpp` | 统一回填 `UIImage` 纹理、`UIText` 字体/图集、`UIRoot.defaultTexture`，失败回退并 WARN |
| | `editor/ui/InspectorPanel.cpp` / `PropertyRegistry.cpp` / `GuiDrawers.h/.cpp` | 注册 UI 组件绘制器；`UILayout` 受控灰色提示；修改 `defaultTexture`/字体路径后即时重新绑定 |
| | `editor/core/PlayModeController.cpp` | 播放/停止时重置 UI 交互状态，避免跨快照悬挂状态 |
| 主题资产/工具 | `assets/textures/gui/panel9.png`、`button9.png`、`slider9.png`、`README.md` | 默认中性可染色九宫格主题与来源/授权/使用说明 |
| | `tools/gen_ui_theme.py` | 主题纹理确定性生成脚本（Pillow，4× 超采样） |
| 工程文件 | `GSEngine.vcxproj/.filters`、`GSEngineEditor.vcxproj/.filters` | 登记 M3 新增源文件与过滤器 |
| 测试/验收（临时，不入产品） | `x64/m1_obj/gui_m3_test.cpp` + `build_gui_m3_test.py` | 无头测试 492 项：布局组横/纵/9 宫格对齐/拉伸跳过/嵌套 UIRoot、布局控制标记、滚动范围/夹取/拖拽日志/滚轮、CPU 裁剪（sprite/text 局部与完全裁剪、内容适配提前跳过）、嵌套滚动/裁剪、`PickUIEntity`（遮挡/子节点/裁剪/滚动视口）、M3 序列化确定性、播放态编辑禁用、改父保持世界位置与单步撤销等 |
| | `x64/m1_obj/gen_ui_m3_demo.py`、`ui_m3_demo.scene` | 43 实体演示场景：StackPanel + 6 按钮、ScrollPanel + 20 行文本、ThemeSlider、StackTargetCard 等 |
| | `x64/m1_obj/ui_m3_editor_verify.py` | 真实编辑器自动化：Win32 输入注入 + GDI 截图 + 日志/像素断言（可重复执行） |

#### 2.3.3 关键设计决定与真机验证发现的问题

1. **布局组改写偏移而非 Transform**：`UIStackLayout` 只计算子节点目标左上角并反推出 `UILayout.offset`，保持锚点/宽高与场景文件语义一致；运行时标记 `layoutControlled` 不序列化，下一帧由布局树重新推导。这样布局组、Inspector、撤销与场景序列化之间没有额外状态耦合。
2. **9 宫格对齐的轴语义修正（真机验证发现）**：初版把 `upperCenter` 在纵向排布时误当成「水平居中且纵向起始」以外的组合，导致按钮被放到面板左侧而非水平居中。修正为：行词（Upper/Middle/Lower）控制交叉/纵向，列词（Left/Center/Right）控制横向；按横/纵方向分别取 `mainAlign` 与 `crossAlign`。修正后 6 按钮在面板内水平居中、纵向依次排布，实机截图与像素断言均通过。
3. **滚动范围必须包含 0 偏移（真机验证发现）**：初版用 `minOffset = min(0, ...)` 但 `maxOffset = viewport.min - content.min`，当内容带顶部/左侧内边距（content 起点大于 viewport 起点）时初始偏移会被夹到负值，导致内容刚进入就上移、顶部 padding 被吞掉。修正为 `minOffset = min(0, viewport.max - content.max)`、`maxOffset = max(0, viewport.min - content.min)`，保证 0 始终合法且初始无偏移；演示场景滚动范围修正为 y `(0, -180)`，滚轮 -120 得到偏移 -48。
4. **裁剪在 CPU 侧完成而非模板缓冲**：`GuiClipRenderer` 作为 `IRenderer2D` 装饰器统一处理 sprite/quad 与文本，按裁剪矩形交叉、丢弃空区域、对部分相交重算 UV；旋转 sprite 原样转发。滚动区内容未溢出时 `ApplyClips` 不设置裁剪，保持与 M1/M2 相同的合批路径。
5. **运行时字段不入序列化**：滚动偏移、内容矩形、布局控制标记、裁剪矩形、纹理/字体指针均为运行时字段；保存/加载往返仍保持确定性。因此停止播放还原快照后滚动偏移回到 0（属于快照语义），实体布局/层级全部按快照恢复。
6. **场景视图编辑与运行交互隔离**：编辑态只在非播放时显示 UI 边框并允许拖动；播放态所有 UI 编辑入口（拾取、启动拖动、改 offset）全部跳过。拖拽开始即记录起始偏移，移动中直接写当前值，松开仅在变化时入撤销栈，避免点击未移动产生空撤销；受布局组控制的子节点只选中不拖动。
7. **层级拖拽改父保持世界位置**：改父通过结构命令先序列化/恢复整棵场景，再做 `RefreshTransforms` 与 UI 重新布局；因此撤销能一步恢复父级、顺序、布局偏移与原视觉结果。层级搜索期间自动展开命中分支，拖拽目标以实际悬停行/空白区域判定。

#### 2.3.4 验证记录

- **构建**：`python x64/m1_obj/build_engine.py` → `engine sources: 96`，96/96 编译成功，0 failed / 0 warnings，`GSEngine.lib` rc=0；`python x64/m1_obj/build_editor.py` → `editor sources: 25`，25/25 成功，0 failed / 0 warnings，`GSEngineEditor.exe` 链接 rc=0。
- **无头单测**（`x64/m1_obj/gui_m3_test.cpp` + `build_gui_m3_test.py`）：**`GUI M3 tests passed: 492 checks`**。覆盖新增 `UIStackLayout` 横/纵/9 宫格（含修正后的 UpperCenter/LowerCenter 偏移）、拉伸子节点跳过、嵌套 UIRoot；`UIScrollRect` 布局范围、夹取、拖拽偏移、内容适配提前不裁剪；顶部 padding 初始偏移保持（新增回归测试）；CPU 裁剪矩形与 UV 重算；`PickUIEntity` 精确拾取；M3 序列化往返确定性与运行时字段不写出。
- **真实编辑器自动化**（`x64/m1_obj/ui_m3_editor_verify.py`，43 实体 `ui_m3_demo.scene`，**44/44 项通过**，退出码 0，日志 57 行，0 ERROR/WARN/Validation）：
  - 加载：日志「场景已加载: 43 实体」；编辑态 StackPanel/ScrollPanel/卡片蓝色矩形边框可见，无预选橙色；点击卡片空白处 `(910,125)` 精确选中 `StackTargetCard` 并出现橙色边框、日志仅「编辑器: 开始拖动 UI 布局 'StackTargetCard'」，点击子标题 `(910,95)` 精确选中 `CardTitle`（截图 `ui_m3_00_edit.png`、`01_card_selected.png`）。
  - 受控子节点：点击 `StackButton 1` 边缘只选中、不打印开始拖动；Inspector 显示「由布局组控制」灰色提示且偏移为 `45, 12, 240, 44`（截图 `ui_m3_02_controlled_selected.png`、`ui_m3_inspector_controlled.png`）；尝试拖动不改变偏移、布局区域像素差 0。
  - 拖拽与撤销：拖拽卡片 `(910,125)→(970,165)` 日志偏移 `(859.9, 109.5, 220.0, 130.0)`（期望 `(859.86,109.45,220,130)`，容差 1.2）且仅 1 条拖动日志；新位置出现橙色卡片像素、旧位置变暗并出现新橙色边框/旧边框消失（截图 `ui_m3_04_card_dragging.png`、`05_card_dragged.png`）；Ctrl+Z 日志「编辑器: 已撤销 '拖动 UI 布局'」一次，视觉与偏移恢复、旧边框重现（截图 `ui_m3_06_card_undo.png`）。
  - 播放态：F5 日志「播放模式: 开始播放（快照 49307 字节）」；全部 UI 编辑边框隐藏；点击 StackButton 1 日志「UI 交互: 按钮 'StackButton 1' 点击」一次；滚轮 -120 日志「UI 交互: 滚动区 'ScrollPanel' 偏移=(0.0, -48.0) 范围=(0.0, -180.0)~(0.0, 0.0)」；拖拽滚动日志偏移 `(0.0, -148.7)`（期望 -148.67，容差 2）；滚动前后内容像素差 17310，裁剪区外世界像素差 0，卡片像素差 0；滚动区上下裁剪带最大亮度和 90/90/90（无文本漏出，截图 `ui_m3_07_play_initial.png`、`08_scroll_before.png`~`11_scroll_dragged.png`）；播放态拖拽卡片无编辑日志且像素差 0；Shift+F5 日志「播放模式: 已停止并还原到播放前快照」，UI 边框恢复（截图 `ui_m3_12_play_edit_attempt.png`、`13_stopped.png`）。
  - 层级搜索/改父/撤销：搜索框输入 `Stack` 自动过滤并展开分支（截图 `ui_m3_14_hier_search.png`）；拖拽 `StackButton 1` 到 `StackTargetCard` 日志「编辑器: 实体 'StackButton 1' 改父 → 新父级（保持世界位置）」一次，按钮保持世界位置叠放在卡片上，原位置变为按钮 2 青色且其余 5 按钮上移重排（截图 `ui_m3_15_reparented.png`）；Ctrl+Z 日志「编辑器: 已撤销 '拖拽改父'」一次，卡片橙色/按钮蓝色布局与视觉全部恢复（截图 `ui_m3_16_reparent_undo.png`）。
- **截图人工核对**：已检查 `ui_m3_00_edit.png`（6 按钮居中列排布、蓝色 UI 边框仅覆盖 UI、滚动/滑条文本正常）、`ui_m3_inspector_controlled.png`（「由布局组控制」提示与九宫格/按钮绘制器正常）、`ui_m3_11_scroll_dragged.png`（滚动后从第 07 行开始、视口上下边界裁剪干净，无世界相机缩放）、`ui_m3_15_reparented.png`/`16_reparent_undo.png`（改父后按钮叠在卡片且其余按钮重排、撤销完整恢复）。

#### 2.3.5 已知限制与后续

- `UIScrollRect` 滚动偏移为运行时状态，不写入 `.scene`；停止播放还原快照会回到 0 偏移。后续如需持久化滚动位置再单独设计。
- 场景视图 UI 边框只画轴对齐矩形，旋转 UI 的编辑边框不随之旋转；当前 UI 布局本身按轴对齐矩形工作。
- 场景视图优先拾取最上层 UI 实体，因此按钮子标签覆盖区域会先选中子标签；按钮本体可通过边缘/无子节点区域选中，这与 UI 层级语义一致。
- `x64/m1_obj/` 下 `ui_m3_*` 截图/日志/脚本及 `gen_ui_m3_demo.py` 均为本轮临时验收产物，不进入产品源码；后续实机验收如发现问题，将根据用户日志与截图继续修正。
- 当前 M3 自动化验证通过，**等待用户实机验收**。


### 2.4 编辑器缩放时字体模糊/断裂修复（2026-12-21）

#### 2.4.1 问题与根因

- **现象**：编辑器窗口缩放（非最大化）时，场景视口中的 UI 文本变得模糊、笔画断裂、难以辨认；最大化时相对清晰。
- **根因**：引擎通用字体 `fonts/gui/noto16.fnt` 是 16px 抗锯齿位图字体（`smooth=1 aa=1`），但字体图集通过 `ResourceManager::LoadTexture` 按默认 `TextureFilter::Nearest` 上传。当 UI 根缩放系数小于 1（1600x900 窗口下场景视口约 954x522，根缩放约 0.735，16px 逻辑字约渲染为 11.8px）时，最近邻缩小会把细笔画整列/整行跳过，造成断裂；最大化后根缩放大于 1，放大采样反而不会丢笔画，所以出现「只有最大化清晰」。
- **既有约定**：`FontData::Smooth()` 已从 `.fnt` 解析 `smooth=1/0`，本次把该语义真正落实到纹理采样；硬边字体（如旧 `yahei16.fnt`）仍保持最近邻。

#### 2.4.2 修复方案

- **字体图集按 smooth 选过滤**：`ResourceManager` 新增 `LoadFontAtlas(const FontData&)`，`smooth=1` 的字体图集使用新增过滤模式 `TextureFilter::LinearMinify`，`smooth=0` 仍用 `Nearest`；图集缓存键使用 `path + "#smooth"`，同一路径可同时保留普通最近邻纹理与平滑字体图集。`SceneTextureBinder`（编辑器场景 UI）与 `ConsoleLayer`（游戏内控制台）统一改走 `LoadFontAtlas`。
- **可分离 min/mag 过滤**：仅改成全局 `Linear` 会让最大化放大时也做双线性插值而变糊。`TextureFilter::LinearMinify` 语义为「缩小时 `GL_LINEAR` / `VK_FILTER_LINEAR`，放大时 `GL_NEAREST` / `VK_FILTER_NEAREST`」，GL 与 Vulkan 后端的纹理采样器均支持 min/mag 分离；这样窗口缩小时文字平滑可读，最大化放大时仍保持位图字体的清晰边缘。
- **热重载兼容**：`ResourceManager::ReloadTexture` 处理 `#smooth` 缓存键时剥离后缀再拼资源路径，`ReloadAllTextures` 可正常原地重载平滑字体图集。
- **日志**：平滑字体图集加载日志显示 `纹理已加载: fonts/gui/noto16.png (2048x1024, LinearMinify)`，便于实机验收确认生效。

#### 2.4.3 修改文件

| 文件 | 说明 |
| --- | --- |
| `src/render/Texture.h` | 新增 `TextureFilter::LinearMinify`（缩小线性、放大最近邻） |
| `src/render/backend/gl/GLTexture.cpp` | `MIN_FILTER` / `MAG_FILTER` 分离映射；mipmap 路径同步支持 |
| `src/render/backend/vk/VKTexture.cpp` | Vulkan 采样器与 mipmap blit 同步支持可分离过滤 |
| `src/foundation/ResourceManager.h/.cpp` | 新增 `LoadFontAtlas`、按过滤方式创建图集纹理、`#smooth` 热重载路径处理 |
| `editor/core/SceneTextureBinder.cpp` | 编辑器 UI 字体图集改用 `LoadFontAtlas` |
| `src/app/ConsoleLayer.cpp` | 控制台字体图集改用 `LoadFontAtlas` |

#### 2.4.4 验证记录

- **构建**：`python x64/m1_obj/build_engine.py` → 96/96 编译成功，0 failed / 0 warnings，`GSEngine.lib` rc=0；`python x64/m1_obj/build_editor.py` → 25/25 编译成功，0 failed / 0 warnings，正式 `x64/Debug/GSEngineEditor.exe` 链接 rc=0。
- **无头单测**：`python x64/m1_obj/build_gui_m3_test.py` → **`GUI M3 tests passed: 492 checks`**。
- **真实编辑器自动化**（使用当前正式 exe 的副本并加载默认停靠布局，避开用户实机验收后保存的 `x64/Debug/imgui.ini` 自定义布局；`ui_m3_editor_verify.py`）：**44/44 项通过**，退出码 0，日志 57 行，0 ERROR/WARN/Validation；拖拽、滚动、裁剪、改父与撤销行为均未受字体改动影响。
- **截图人工核对**（临时探针 `x64/m1_obj/probe_font_scale.py`）：
  - 1600x900（根缩放约 0.735，日志确认 `LinearMinify`）：与修复前最近邻截图 `font_probe_old_text2x.png` 对比，修复后 `font_probe_text2x.png` 细笔画完整、无断裂，中文与英文字母均可辨认。
  - 真正最大化（2560x1369 截图，根缩放大于 1）：`font_probe_max_text.png` 及 3x 局部 `font_probe_max_zoom.png` 文字边缘清晰、无放大糊化，保留位图字体观感。
- `font_probe*`、`ui_m3_fontfix*`、`GSEngineEditor_test.exe` 均为临时验证产物，位于 `x64/m1_obj/`，不进入产品源码。


### 2.5 UI 实现架构审查与去重整理（2026-12-21）

#### 2.5.1 审查结论

- **边界与依赖**：`src/framework/gui` 不包含 imgui/SDL/GL/Vulkan/文件读取代码，只依赖引擎核心、实体组件与渲染抽象；`editor/core` 不包含 imgui/SDL/GL；旧 `framework/ui` 与新 `framework/gui` 交叉引用为 0；`.scene` 版本与确定性序列化保持不变。
- **发现并修正的冗余**：
  1. `GuiRender.cpp` 与 `UISystem.cpp` 各自维护一套 UI 树构建与命中链收集逻辑，导致渲染/拾取与输入路由顺序、裁剪语义可能分叉，且每次输入事件重复构建两棵树。现统一为 `framework/gui/GuiTree.h/.cpp`（共享 `UiTree` + `CollectUIHits`），`UpdateLayout(scene, tree)` 一次构建同时完成布局、裁剪与命中；`RenderUI`、`PickUIEntity`、`UISystem` 共用同一顺序与裁剪规则。
  2. 编辑器多处重复逻辑收口：`IntersectRects` 统一用于布局裁剪 `GuiRender` 与场景叠加层 `SceneViewPanel`；`SceneViewPanel` 叠加层与 `HierarchyPanel` 的创建菜单改用共享树/表驱动；`EditorActions` 合并 Canvas/默认布局/UI 实体创建辅助；`GuiDrawers` 抽取文本编辑缓冲、资源路径选择、颜色行辅助；`SceneTextureBinder::NeedsRebind` 统一 Inspector/SceneCommands 的资源重绑类型判断；`UIToggle` 合并选中标记绘制；各 UI 组件反序列化统一改用 `component_detail::ReadFloat/ReadColor/WriteColor`。
  3. 清理未使用 include、过时注释与 `HierarchyPanel` 用魔法整数表示待创建 UI 类型的状态（改为 `std::optional<UIElementKind>`）。

#### 2.5.2 修改文件

| 文件 | 说明 |
| --- | --- |
| `src/framework/gui/GuiTree.h/.cpp`（新增）、`GSEngine.vcxproj/.filters` | 共享 UI 树构建、候选判断与分层命中链；登记进引擎工程 |
| `src/framework/gui/GuiRender.cpp`、`UISystem.cpp`、`GuiRect.h` | 共享 `UpdateLayout(scene, tree)` / `IntersectRects`，去掉两套重复树与命中实现 |
| `src/framework/Components.h`、`gui/UGraphic.cpp`、`UIInteractive.cpp`、`UIRoot.cpp`、`UIText.cpp`、`UISlider.cpp`、`UIScrollRect.cpp`、`UIStackLayout.cpp`、`UIToggle.cpp`、`UIButton.cpp` | 统一反序列化辅助；去重 Toggle 选中标记绘制；清理无用 include |
| `editor/ui/SceneViewPanel.cpp` | 复用 `UiTree::ChildrenOf` 与 `IntersectRects`，去掉本地叠加层树构建 |
| `editor/ui/HierarchyPanel.h/.cpp` | 创建 UI 菜单表驱动，待创建类型改为 `std::optional` |
| `editor/core/EditorActions.cpp` | 合并默认布局与 UI 实体创建辅助 |
| `editor/ui/GuiDrawers.h/.cpp` | 抽取文本编辑/资源路径/颜色行辅助，保留既有 Inspector 行为与标签 |
| `editor/core/SceneTextureBinder.h/.cpp`、`editor/ui/InspectorPanel.cpp`、`editor/core/SceneCommands.cpp` | 统一资源重绑类型判断 |

#### 2.5.3 验证记录

- **构建**：`python x64/m1_obj/build_engine.py` → 97/97 编译成功，0 failed / 0 warnings，`GSEngine.lib` rc=0；`python x64/m1_obj/build_editor.py` → 25/25 编译成功，0 failed / 0 warnings，`GSEngineEditor.exe` 链接 rc=0。
- **无头单测**：`build_gui_test.py` → **215 checks**；`build_gui_m2_test.py` → **262 checks**；`build_gui_m3_test.py` → **492 checks**，全部通过。
- **真实编辑器自动化**：使用测试副本与默认停靠布局运行 `ui_m3_editor_verify.py` → **44/44 项通过**，退出码 0，日志 57 行，0 ERROR/WARN/Validation，覆盖编辑叠加层、拾取/拖拽/撤销、播放态交互与滚动裁剪、层级改父与撤销。
