# UI系统改进

依据：docs/UI改进方案计划书.md（P3-E1/E2/E3，E4 可选）。日志路径按用户要求为 log/UI系统改进.md。

## 计划书审查结论
- 方案可行：E1 运行时世界拾取、E2 创建入口/模式切换、E3 Screen Space-Camera 三阶段依赖清晰，可复用现有 UIRoot/UILayout/GuiRender/UISystem/SceneViewPanel 链路。
- 约束确认：scene 版本不 bump；framework/gui 不读场景相机组件、不引入 imgui/SDL/GL/VK/文件 IO；新增 include 仅 render/Camera3D.h；UISystem 不判 renderMode；渲染与拾取共用同一 canvasWorld 解算出口。
- 已知基线缺口：历史 969 项回归基线对应的部分中间产物（x64/m1_obj）缺失，按计划新增常驻无头自测 `--selftest=ui`（UiSelfTest）并纳入 `--selftest=all`。
- targetCamera 序列化为场景实体编号（1 起，0=自动主相机），组件 ToJson/FromJson 通过 SceneSerializer 安装的实体引用编解码上下文转换，加载后在全部实体建好后再回填，避免依赖加载顺序。

## 验证方式
- 每阶段：vcxproj_build.py Debug 构建 GSEngine.vcxproj / GSEngineEditor.vcxproj（0 warning）→ `--selftest=ui` 断言 → GL/Vulkan rendercheck 截图自检 → 更新本日志。

## 进度

## P3-E1 运行时世界拾取（完成）
- Camera3D 新增 `GetInverseViewProjection/ScreenPointToRay`（像素左上 y 向下 → NDC → 近远平面反投影，纯 GL 数学），`ScenePicking::MakeCameraRay` 改为薄转发。
- UISystem 新增 `UiWorldPointerSource{const Camera3D*, const Camera2D*}` + `SetWorldPointerSource`；Reset 清空；未注入维持 Overlay 旧路径。
- GuiRender/GuiTree 统一命中 `CollectUIHitsUnified`：Overlay 链整体优先，其次非 Overlay 画布经 `ResolveCanvasPointerUI`（3D 射线-平面 / 2D 平面逆变换）转 UI 局部坐标；WorldSpace 渲染与拾取共用 ApplyLayout 解算的 `canvasWorld/canvasPerUnit`。
- `RenderUIWorld3D` 改为复用 RenderTree + GuiSpriteCollector + GuiClipRenderer，支持 Button/Slider/Toggle/裁剪/文字等；`UISystem` 指针/拖拽增量改走 UI 局部坐标。
- 宿主接线：SceneViewPanel 播放态按当前视图注入 `m_Camera3D` / `m_Camera`，编辑态清空；悬停世界 UI 时吞掉 2D 平移与 3D 轨道/平移输入。
- 测试：`GSEngine(308)` / `GSEngineEditor(46)` Debug 0 warning；`--selftest=ui` 79 checks / 0 failures（3D+2D 按钮 hover/press/click、滑条拖动、滚轮滚动、平行/背面未命中、Reset、两遍 Save 稳定）；`demo_ui_world3d.scene` 补 Camera + WorldButton/Slider/ScrollRect，GL/VK `--rendercheck` 截图目测：Overlay 左上角、世界画布按钮/滑条/滚动裁剪正确、两后端一致；旧 7 场景 rendercheck 双后端均通过（demo_mixed/alpha/translucent 当前哈希 = E1 前 02:15 Release 二进制，非本次 UI 改动）。

## P3-E2 编辑器创建入口与模式切换体验（完成）
- Hierarchy「UI」创建菜单拆两项：`Canvas（Overlay）` / `Canvas（World Space）`（右键子菜单与顶部「＋ UI」共用），两者各一条 `SceneStructureCommand`（一步撤销整棵）；无 UIRoot 时自动补建 Overlay Canvas 逻辑不变。
- 新增 `UIElementKind::CanvasWorldSpace` 与公共 `CreateCanvasEntity(scene, worldSpace, sceneView)`：WorldSpace 置于当前视图中心、`worldScale` 保持默认 0.5；3D 视图朝向直接取 `m_Camera3D` 视图矩阵行向量（right/up/back，画布 +Z 法线朝相机，`quat_cast` 写画布实体 Transform），2D 视图 rot=0；只写 Transform，不加创建快照字段。
- `EditorContext::sceneView`（`EditorSceneViewInfo`）由 `SceneViewPanel::UpdateCamera3D` 每帧填写（3D 轨道=目标点/自由相机=目标/场景相机=相机前方轨道距离；2D=相机中心世界坐标）。
- Inspector `DrawUIRoot`：Overlay↔WorldSpace 互切走既有 `ComponentFieldCommand`（行为空差异自动入栈）；切 Overlay 不归零 Transform，非零/非单位变换时灰字提示 `Overlay 模式下 Transform 不参与渲染`；WorldSpace 固定提示 `需相机渲染才在游戏内可见；编辑器场景视图始终可见可编辑`（`PropertyDrawContext` 新增只读 `transform` 指针）。
- 测试：`GSEngine(308)` / `GSEngineEditor(46)` Debug 0 warning；`--selftest=ui` 117 checks / 0 failures（新增 E2：2D/3D 摆位与朝向、默认 worldScale、正对投影居中、结构命令一步撤销/重做、模式切换字段命令撤销且 Transform 不归零、重开场景序列化稳定）；`--selftest=all` 全绿；`demo_ui_world3d.scene` GL/VK rendercheck 哈希 `A089DD83927898E0` / `962699D1BC2FEE1C` 与 E1 完全一致（旧场景视觉零变化）。

## P3-E3 Screen Space - Camera（完成）
- E3.1 数据与序列化：`UIRoot` 新增 `EntityId targetCamera{}`（空 = 自动 `Camera::FindActive`）、`float planeDistance = 5.0f`（非法值钳 5.0 + WARN 一次）；`ToJson/FromJson` 仅在 `renderMode == screenSpaceCamera` 输出/读取新键，旧模式字节零变化。SceneSerializer 保存/加载期间 RAII 安装 `UIRootEntityRefCodec`（`targetCamera` 写/读存档实体序号 1 起，0=空）；无 codec（组件字段撤销快照）读写打包 u64 原始句柄，可无损 roundtrip。`LoadEntityItems` 改为三遍：先建全部实体/id/uid/active/bySerial，再安装 decode codec 写 transform/components（支持前向引用），最后绑定 parent。
- E3.2 解算与相机注入：`GuiRender` 增加 `UiCameraResolver`/`UiCameraSnapshot` 协议（宿主每帧注入，GuiRender 不读场景 Camera 组件）；`UISystem::Reset` 清 resolver。`ApplyLayout` 新增 ScreenSpaceCamera 分支：`canvasWorld = inverse(camera.GetView()) * translate(0,0,-planeDistance) * scale(scaleMul)`；`perUnit = frustumHeight / referenceResolution.y`，透视 `2*planeDistance*tan(fovY/2)`、正交 `2*orthoSize`；忽略画布自身位置/旋转，保留世界缩放（取 `WorldScale3D()` xy 均值，避免 3D 旋转污染缩放）；`snapshot.camera.SetViewport(viewport)`。`ResolveSsCameraLayout` 对 Invalid 不设有效标志（不绘制）+ WARN 一次，FallbackToActive WARN 一次。配置宿主规则 `editor/core/UiCameraResolve.h::ResolveUiCameraTarget`：空目标→自动活动相机；悬挂引用→回落活动相机；指向存在但非 Camera/inactive→Invalid 不回落；所有解析要求实体 active。
- E3.3/E3.4 渲染、拾取与编辑覆盖层复用：`RenderUI` 跳过 SS-Camera 画布；`RenderUIWorld3D` 绘制所有非 Overlay 且 `canvasWorldValid` 的画布（共享 3D 深度，可被更近物体遮挡/遮挡更远物体）。3D 指针换算/拾取/`PickUIEntityWorld3D` 与 `DrawUIEditOverlays` 统一复用 `canvasWorld/canvasPerUnit`；SceneViewPanel 在 `RenderScene` 中安装 `ResolveUiCameraForSceneView` 回调指向 EditorContext 场景，编辑态选框按解算结果投影；2D 视图不绘制 SS-Camera 画布。
- E3.5 Inspector：renderMode 三项下拉；新增目标相机摘要（自动/活动相机、引用失效回落、已禁用/非 Camera 不绘制）、「自动」「使用所选」按钮、`planeDistance` 拖拽行（≥0.05）与提示文案；全部编辑走 `TrackEdit`/`ComponentFieldCommand`。
- E3.6 样例与截图自验：新增 `assets/scenes/demo_ui_sscam.scene`（Camera + 近/远立方体 + SS-Camera 画布：文本/按钮/滑条/两个 UIImage 重叠面板）；GL/VK `--rendercheck --view=3d --size=1280x720 --frame=3` 截图 `log/e3_sscam_gl.png` / `e3_sscam_vk.png`（哈希 `0CEED587FE71DB2B` / `2837E8C2EEE2FC77`）：近红立方体遮挡右上方黄色 UI 面板（仅露极小左上角），绿色 UI 面板盖住远处蓝色立方体；两后端画面一致。临时把 Camera z 从 10 移到 15（距平面更远）渲染 `log/e3_sscam_z15_gl.png`：UI 各元素像素位置与尺寸完全不变、黄色面板完整显现（红立方体现位于画布平面后方），立方体随距离缩小/位移，验证屏幕大小恒定与平面深度关系。
- 与 Unity 差异：不实现多相机合成/每相机独立 Event Camera，Event Camera 恒为解析出的 Render Camera；单一宿主 resolver 快照；无额外 UI 专用相机渲染管线，全部复用 WorldSpace 的 3D 渲染与拾取链路。
- 测试：`GSEngine(308)` / `GSEngineEditor(46)` Debug 0 warning；`--selftest=ui` 226 checks / 0 failures（新增 E3：SS 序列化/前向引用/旧模式无新键/无 codec 快照/钳制；透视+正交 perUnit 与四角映射、相机移动屏幕恒定 vs WorldSpace 缩小、画布位置旋转忽略+缩放 2×、无效目标不绘制；SS 画布 3D 射线拾取、指针换算、按钮点击、滑条拖动、相机移动后仍一致）；`--selftest=all` 全绿；回归 `demo_ui_world3d.scene` GL/VK 哈希 `A089DD83927898E0` / `962699D1BC2FEE1C` 与 E2 基线完全一致。

## 编辑器/运行时 Overlay 统一按 Unity 屏幕空间语义 + 相机模式任意指定相机（完成）
- 对照 Unity UGUI：Screen Space - Overlay 在编辑器 Scene 视图与运行时都按屏幕空间绘制（独立屏幕相机、忽略 Transform/相机、恒在世界之上，画布尺寸取视口，参考分辨率仅参与缩放模式）；World Space 才是世界中的 3D 平面物体。此前把 Overlay 在编辑器 3D 视图里当世界实体（甚至 1:1 世界单位）的做法与 Unity 不符，已整体移除 `UiOverlay3DPreview` 注入与相关分派。
- `GuiRender`：`ApplyLayout` 的 Overlay 分支恢复 `canvasRect = ResolveCanvasRect(viewport)`（视口 UI 尺寸）、`canvasWorldValid=false`；`RenderUI` 始终走独立屏幕空间段；`RenderUIWorld3D` / `PickUIEntityWorld3D` / `CollectUIHitsUnified` / `ResolveCanvasPointerUI` 明确跳过 Overlay；`SceneViewPanel` 删除 3D 预览注入，编辑态与播放态 3D 视图都让 Overlay 铺屏、WorldSpace/SS-Camera 走 3D 世界；`DrawUIEditOverlays` 中 Overlay 恢复屏幕空间选框，World/SS 仍按 `canvasWorld` 3D 投影。
- 相机模式可任意指定相机 + 2D 视图可见（对照 Unity Screen Space - Camera）：
  - Inspector `screenSpaceCamera` 的「渲染相机」下拉列出场景全部 Camera 实体（含禁用标记，自动/活动相机为首项），保留「使用所选」；无 Camera 实体时给出创建提示。
  - `ResolveUiCameraTargetOrFallback`：3D 视图目标为空/悬挂且无可用场景相机时兜底编辑器视图相机并以 `previewScale=0.5` 缩小预览；显式指向非 Camera/禁用实体仍 Invalid 不回落。
  - 修复默认 2D 视图下相机模式完全不可见的问题：`GuiRender` 新增 `SetUiSsCamera2DPreview/HasUiSsCamera2DPreview`，2D 视图启用后 ScreenSpaceCamera 画布按参考分辨率布局、以视口高度适配居中屏幕空间绘制与命中（`ResolveCanvasPointerUI` 同步分支），无场景 Camera 实体也能显示/点选；`SceneViewPanel` 2D 视图开启、3D 视图关闭，2D 选框与 UILayout 拖动同步支持；3D 视图/运行时仍按目标相机 3D 平面渲染与射线拾取。
- 验证：`GSEngine(308)` / `GSEngineEditor(46)` Debug 0 warning；`--selftest=ui` 260 checks / 0 failures（新增 2D 视图 SS-Camera 屏幕预览/拾取/无相机兜底断言；Overlay 屏幕空间断言；相机任意指定、无场景相机兜底 0.5 预览与 perUnit、显式非 Camera 不回落）；`--selftest=all` 全绿；GL `--rendercheck=scenes/demo_ui_world3d.scene --view=3d --frame=3` 截图 `log/overlay_screen_3d.png`：Overlay 文本铺在屏幕左上角（屏幕空间），World 画布在 3D 世界中带透视与深度关系；`scenes/demo_ui_sscam.scene --view=2d` 确认相机模式 UI 在默认 2D 视图正常显示。
