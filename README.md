# GSEngine

一个从 `EVAEngine` 里剥出来的**纯引擎**：C++20 + SDL3 + OpenGL 3.3 / Vulkan 双图形后端（启动期切换），Windows 桌面优先，
静态库形态（`GSEngine.lib`）。

**它不含任何玩法。** 游戏规则、战斗、事件剧情、菜单配置都由下游的游戏工程（以及后续的脚本层）
提供，引擎只负责"让东西出现在屏幕上、让按键被翻译成动作、让文件被读进内存"。

---

## 边界：什么算引擎，什么不算

| 搬进来了 | 职责 | 代表文件 |
|---|---|---|
| `core/` | 类型、日志、断言、时间、事件、RNG、SlotMap、UTF-8 | `Log.h` `Event.h` `Utf8.h` |
| `platform/` | 窗口、输入、文件、音频设备、高精度睡眠（SDL 只在这里） | `backend/SDLWindow.cpp` |
| `render/` | Device / Texture / Shader / Buffer / FBO / Camera2D / 合批渲染器 / Camera3D / Renderer3D / Mesh / Model / 自动合批规划 / 光照数据与选光 / 后处理链 / 渲染调试档位 | `SpriteBatch.cpp` `Mesh.cpp` `Model.cpp` `InstanceBatch.cpp` `LightData.h` `LightSelection.h` `PostProcess.h` `RenderDebug.h` `backend/gl/GLRenderer3D.cpp` `backend/vk/VKRenderer3D.cpp` |
| `assets/` | 资源根寻址、图片解码、BMFont、图集、模型导入器（OBJ / glTF·GLB） | `AssetPaths.h` `TextureAtlas.h` `loaders/ModelLoader.cpp` `loaders/GltfModelLoader.cpp` |
| `foundation/` | 资源管理、模型缓存、光照装配（`Lighting/`：LightingAssembler / LightSelector / CascadedShadow）、地形数据与编解码（`Terrain/`：TerrainTile / TerrainCodec / TerrainLod）、地形夹具（TerrainFixture）、世界分块与流送（`World/`：WorldLayout / WorldIndex / CellPackage / CellIO / StreamScheduler / TerrainPatch）、文本排版、音频系统、输入映射、控制台、调试绘制 | `TextRenderer.cpp` `AudioSystem.h` `ModelCache.cpp` `Lighting/LightingAssembler.cpp` `Terrain/TerrainCodec.cpp` `TerrainFixture.cpp` `World/StreamScheduler.cpp` |
| `app/` | `Application`（组合根）、`Layer` / `LayerStack`、`EngineContext` | `Application.h` |
| `framework/` | 场景与实体、动画、瓦片地图、2D/3D 渲染组件（`SpriteRenderer` / `MeshRenderer` / `Camera` / `Rotator`）、世界流送宿主（`World/WorldHost`）、地形组件/资产/系统（`Terrain/Terrain` / `TerrainDataAsset` / `TerrainSystem`）、GUI 组件体系 | `Scene.h` `MeshRenderer.h` `Camera.h` `Rotator.h` `World/WorldHost.h` `Terrain/TerrainSystem.h` `UISystem.h` |

| 留在游戏侧（**没有搬**） | 为什么 |
|---|---|
| `framework/battle/`（回合制状态机、伤害公式、BattleUnit） | 「速度决定先手」「atk − def/2」是玩法规则，换一个游戏就不成立。后续用脚本重建 |
| `framework/event/`（JSON 事件脚本解释器及其指令集） | 不同游戏有不同的事件模型；它属于内容层，不属于引擎 |
| `src/game/**` 全部 | 游戏逻辑与内容（`FieldLayer`、`GameState`、`GameDatabase`、`PartyJoin`、`EquipItem`、`FieldSpell`、`LevelUp`…） |
| `tests/**` | 引擎抽取是一次性的结构动作；行为由原工程 `EVAEngine` 的 686 个用例继续守着（tag `m7.0-loop`） |
| 游戏资源（地图 / 音频 / 角色贴图 / 数据表） | 引擎只带最小自检资源，见下 |

---

## 目录

```
GSEngine/
├── GSEngine.slnx            解决方案（VS 2022 17.10+ 的新格式，三个工程：引擎 / 编辑器 / 管理器）
├── GSEngine.vcxproj         ① 静态库工程（Debug/Release · x64）
├── GSEngineEditor.vcxproj   ② 编辑器 exe（ImGui 基础版，M4 体验已落地）
├── GSEngineManager.vcxproj  ③ 项目管理器 exe（游戏工程隔离流水线的可视化入口）
├── src/
│   ├── core/  platform/  render/  assets/  foundation/  app/
│   ├── physics/             物理抽象层：IPhysicsWorld2D/3D、设置、查询、碰撞事件；backend/{box2d,jolt} 是唯一接触第三方物理库的地方
│   └── framework/           场景、瓦片、UI 组件、物理组件（physics/：刚体/碰撞体/角色控制器/平台移动器）
├── shell/                   历史宿主层（保留在磁盘，未纳入解决方案、不参与构建）：main.cpp + EngineShellLayer（2D 自检）+ Scene3DLayer（原 --scene=3d 的 3D 示例 + 2D HUD）
├── editor/                  编辑器源码：main.cpp + EditorLayer + core/（不依赖 imgui）+ ui/（只在这里 include imgui）
├── assets/                  引擎运行时需要的最小资源
│   ├── shaders/gl/sprite.vert|frag   OpenGL 副本（GLSL 330）；Renderer2DFactory / ConsoleLayer 经 ShaderLibrary 读它
│   ├── shaders/gl/mesh.vert|frag     3D 网格着色器 OpenGL 副本（GLSL 330）
│   ├── shaders/gl/mesh_instanced.vert|frag  实例化 3D 网格着色器 OpenGL 副本（GLSL 330）
│   ├── shaders/vk/sprite.vert|frag   Vulkan 副本（GLSL 450，诊断用）；*.spv 为预编译 SPIR-V（提交进仓库）
│   ├── shaders/vk/mesh.vert|frag     3D 网格着色器 Vulkan 副本（GLSL 450）+ mesh.vert.spv / mesh.frag.spv
│   ├── shaders/vk/mesh_instanced.vert|frag  实例化 3D 网格着色器 Vulkan 副本 + 同名 .spv
│   ├── shaders/gl/{shadowdepth,shadowdebug,post*}.*   阴影深度预通道 / 阴影调试叠加 / HDR 后处理链（post.vert + prefilter/down/up/combine/tonemap/grading/fxaa/present）OpenGL 副本
│   ├── shaders/vk/{shadowdepth,shadowdebug,post*}.*   同上 Vulkan 副本 + 预编译 .spv（tools/compile_shaders.bat 一键重编）
│   ├── models/crate.obj|mtl|png     模型验收资产（OBJ + 外部贴图）
│   ├── models/cube.glb              glTF 2.0 二进制验收资产（内嵌贴图）
│   ├── textures/ui_atlas.png        模板精灵默认贴图
│   ├── textures/terrain/checker_a.png|checker_b.png    M17 地形层贴图验收资产（两层权重混合）
│   ├── textures/terrain/heightmap_256.png   M17 高度图导入验收输入（16bit 灰度 PNG）
│   ├── fonts/gui/noto16.fnt|png     控制台与 UI 文本（含中文，Noto Sans SC 烘焙）
│   ├── fonts/NotoSansSC-Regular.otf 编辑器 ImGui 界面中文字体（OFL 1.1，见同目录 LICENSE）
│   ├── scenes/demo.scene            编辑器验收用的最小样例场景（8 个实体，v1 格式）
│   ├── scenes/demo_mixed.scene      2D/3D/UI 混合验收场景（5 个实体，v2：带静态物理碰撞体的旋转精灵 + 贴图立方体 + 相机 + UI 按钮）
│   ├── scenes/demo_models.scene     模型 + 自动合批验收场景（7 个实体：相机 + 地面 + 3×OBJ 箱子 + 2×GLB 立方体）
│   ├── scenes/demo_lighting.scene   M15 开放世界验收靶（27 个实体：512² 地形夹具 + 角色 + 聚光洞穴 + 岩石/木箱 + 雾 + 太阳/聚光/点光，M16/M17 回归基准）
│   ├── scenes/demo_post.scene       HDR + 后处理链验收场景（10 个实体：三块超 1.0 的 HDR 自发光面片 + 阴影体）
│   ├── scenes/demo_alpha_test.scene / demo_translucent.scene   三队列 alpha test / 半透明验收场景（11 / 8 个实体）
│   ├── scenes/demo_stack.scene      2D 积木堆回滚验收场景（7 个实体：地面 + 5 块积木堆 + 角色推块者）
│   ├── scenes/demo_physics2d.scene  2D 物理验收场景（地面/斜坡、箱/球/胶囊/凸多边形/复合形状、trigger）
│   ├── scenes/demo_physics3d.scene  3D 物理验收场景（地面/斜坡、箱/球/胶囊/圆柱、mesh/plane、触发与过滤）
│   ├── scenes/demo_char2d.scene     2D 角色控制器验收场景（斜坡/台阶/窄台/移动平台/推挤）
│   ├── scenes/demo_char3d.scene     3D 角色控制器验收场景（台阶/斜坡/低顶/移动平台）
│   ├── worlds/                      M16/M17 世界验收资产
│   │   ├── world_demo/              8×8 cell 地形世界（R2 新格式：地形实体在 ENTITIES，无 TERRAIN 段，回归基准）
│   │   ├── world_demo_legacy/       旧格式世界（TERRAIN 段）迁移回归样本
│   │   ├── demo_models/             64 cell 纯实体世界（demo_models.scene 打包）
│   │   ├── terrain_layers/          M17 4 层权重混合演示世界（checker_a/b 两层）
│   │   └── heightmap_world/         M17 高度图导入演示世界（16×16 tile，含负 cell）
│   └── data/input.json              动作绑定表（改键不用重编译）
│       data/audio.json              音频登记表（默认是空的，游戏工程替换）
├── manager/                 项目管理器源码（core 纯文件/进程逻辑不依赖 imgui；ui 只在这里 include imgui）
├── template/                游戏项目模板（game/ 基础模板、jrpg/ JRPG 框架模板；project.json.tmpl、vcxproj/slnx、README 与源码骨架）
├── tools/export_sdk.ps1     SDK 快照发布唯一通道（调用 sdk_pack.py 打包 + include 边界自检 + SHA256 + registry）
├── tools/sdk_pack.py        SDK 打包/边界扫描/SHA256/registry 写入（Python 3 标准库）
├── tools/create_project.ps1 从模板创建独立游戏项目（-Template 选模板 id，替换占位符、复制资源基线，支持 -Embed / -GitInit）
├── tools/vcxproj_build.py   无 MSBuild 的 vcxproj 直编（解析 ProjectReference / 生成后事件，供发布脚本与 CI）
├── tools/compile_shaders.bat        用 Vulkan SDK 的 glslc 重编 assets/shaders/vk/*.spv（构建本身不依赖 SDK）
├── tools/rendercheck.ps1    离屏确定性帧哈希批量回归（7 场景 + 2 世界 × GL/VK 第 64 帧，逐位比对基线；支持 -Lod0）
├── tools/worldwalk.ps1      世界流送「穿越走查」回归靶（默认 Release GL 60 s，校验帧耗时/IO/挂载/0 ERROR；支持 -Backends / -OutDir）
├── docs/游戏工程隔离方案计划书.md   引擎 → SDK 快照 → 游戏工程单向流水与项目管理器方案（M0–M4）
├── docs/地形系统方案计划书.md       M17 地形系统（17×17 tile / LOD / 笔刷编辑 / 权重层 / 高度图导入 / 物理碰撞）方案与验收
├── log/项目管理器.md                项目管理器 M0–M4 开发记录、验收证据与偏离项
├── log/添加Vulkan图形库支持.md      双后端的方案、里程碑与每轮实施记录
├── log/添加引擎编辑器.md            编辑器的方案评审、里程碑与每轮实施记录
├── log/添加物理引擎.md              物理引擎（Box2D/Jolt）的方案、里程碑与每轮实施记录
├── log/地形世界分块和流送处理.md    M16 世界分块与流送的方案、里程碑与每轮实施记录
├── log/新增地形编辑器.md            M17 地形系统的方案、里程碑与每轮实施记录（M17.0–M17.6）
└── third_party/             SDL3 / glad / glm / stb / nlohmann / cgltf / Vulkan-Headers + volk + VMA / **imgui 1.93**（编辑器用，已编进库）/ **Box2D v3.2 + Jolt Physics 5.7.0**（2D/3D 物理，已编进库）
```

> **Shell 已移出解决方案（2026-12-20）**：`GSEngineShell.vcxproj` / `.filters` 与 `shell/` 全部保留在磁盘，
> 只是不再登记进 `GSEngine.slnx`、不再参与构建。需要时把工程手动加回解决方案即可恢复。
> 下文凡提到 Shell 的验收描述均为历史记录。

---

## 构建

用 VS 打开 `GSEngine.slnx`，选 `Debug|x64` 或 `Release|x64`：

| 工程 | 类型 | 产物 | 怎么用 |
|---|---|---|---|
| `GSEngine` | 静态库 | `x64/<Config>/GSEngine.lib` | 给下游游戏/编辑器链接，**不能直接运行** |
| `GSEngineEditor` | 控制台 exe | `x64/<Config>/GSEngineEditor.exe` | 编辑器基础版（当前 M4 体验）；方案见 `docs/编辑器基础版方案计划书.md`，过程见 `log/添加引擎编辑器.md` |
| `GSEngineManager` | 控制台 exe | `x64/<Config>/GSEngineManager.exe` | 项目管理器：新建/浏览项目、发布与校验 SDK 版本、锁定到项目（embed）、启动游戏/编辑器 |

> **`.lib` 按 F5 会报「不是有效的 Win32 应用程序」** —— 静态库是零件箱，不是车。
> 想验证引擎装好了没，把 `GSEngineEditor` 设为启动项目再按 F5。

`GSEngineShell` 是早期的最小自检宿主：`EngineShellLayer` 开窗 → 深色清屏 → 用引擎自己的字体画三行字
→ 叠上调试 HUD（F2 开关），串起窗口、渲染器、字体排版、资源缓存四条主干。它既不是游戏也不是编辑器，
2026-12-20 已从解决方案移除；源码与工程文件仍保留在磁盘，必要时可加回解决方案做冒烟测试。

工程选项与母工程一致：`/std:c++20`、`/utf-8`、`/W3`、`/we4458`（局部变量遮蔽成员直接报错）、
`SDL_MAIN_HANDLED`、Release 开全程序优化。

---

## 下游游戏工程怎么用它

1. 新建一个 exe 工程，把 `GSEngine.lib` 与 `third_party/lib/x64/SDL3.lib` 链进去，
   运行时把 `third_party/bin/SDL3.dll` 放到 exe 旁边。
2. 包含目录指向 `GSEngine/src` 与 `GSEngine/third_party/include`。
3. 把引擎的 `assets/` 作为资源根（`AssetPaths` 会在工作目录与 exe 目录上级找 `assets`）。
4. 写一个 `main`，挂上自己的 Layer：

```cpp
#include "app/Application.h"
#include "app/ConsoleLayer.h"
#include "platform/Console.h"

int main() {
    gs::EnableUtf8Console();   // 必须早于任何日志输出
    gs::Log::Init();

    gs::Application app({.width = 1280, .height = 720, .title = "MyGame",
                          .virtualWidth = 320, .virtualHeight = 240});
    if (!app.IsValid()) { return 1; }

    app.PushLayer(std::make_unique<MyGameLayer>());      // 游戏侧：自己实现 Layer
    app.PushOverlay(std::make_unique<gs::ConsoleLayer>());
    app.Run();

    gs::Log::Shutdown();
    return 0;
}
```

引擎能力全部通过 `Layer` 扩展：`OnAttach / OnUpdate / OnRender / OnEvent`，拿到的 `EngineContext`
里有 device、renderer、input、audio、资源管理器。

---

## 编辑器与 imgui

**imgui 1.93 是引擎的正式依赖，不是可选件。** 游戏编辑器（场景编辑、数值调参、资源浏览）会以它为主界面，
所以它被**编进 `GSEngine.lib`**，下游工程只要链接库就能直接用 `ImGui::*`，不必自己再编一遍。

随库提供的内容（精简过的发行版，不是整包）：

```
third_party/include/imgui/
├── imgui.h  imgui_internal.h  imconfig.h
├── imgui.cpp  imgui_draw.cpp  imgui_tables.cpp  imgui_widgets.cpp  imgui_demo.cpp
├── imstb_rectpack.h  imstb_textedit.h  imstb_truetype.h
└── backends/imgui_impl_sdl3.{h,cpp}  imgui_impl_opengl3.{h,cpp}
```

删掉的是用不上的部分：`examples/`、`docs/`、`misc/`，以及 dx9–dx12 / vulkan / metal / glfw / win32 / sdlgpu3 等
其它平台后端（本引擎图形后端是 `render/backend/gl` 与 `render/backend/vk`；编辑器已编入 `imgui_impl_vulkan`，支持 GL / Vulkan 切换）。`LICENSE.txt` 保留在原处。

编辑器工程（`GSEngineEditor`，源码在 `editor/`）现状（M4 体验 —— 好用）：

- 独立 exe，支持 `--api=gl|opengl|vk|vulkan|auto`（默认 `opengl`；`auto` 为 Vulkan 优先、初始化失败回退 GL；无法识别记 WARN 并回退 OpenGL）；`virtualWidth=0` 直接画窗口默认帧缓冲；
- 支持 `--open=<path>`（相对 `assets/` 或绝对路径）；未指定时按 `editor.settings.json` 的 `lastScene` → `assets/scenes/` 首个 `.scene` → 空场景；
- 支持 `--project=<项目根>`（M4 项目模式）：进程内把资源根切到 `<项目>/assets`，`editor.settings.json` 与 `imgui.ini` 落 `<项目>/.editor/`，打开/保存/最近场景全在项目内，多项目互不串目录；路径无效时告警并回退传统模式，无 `--project` 行为不变；
- `ImGuiBackend` 收口初始化/帧序/销毁（Docking 开、多视口关，`imgui.ini` 写在 exe 同目录；启动时校验 `imgui.ini`，损坏/乱码自动删除并重建默认布局 + WARN）；
- 默认停靠布局：左「层级」/ 右「检视」/ 中「场景视图」/ 下「项目 + 控制台」双 Tab + 顶部主菜单（文件/编辑/播放/视图/设置/帮助）+ 工具栏（新建/打开/保存 | 播放/暂停/单步/停止 | 场景名[*] | 状态 | 缩放）+ 底部状态栏（fps / 后端 / 渲染目标 / 场景路径与未保存 `*` / 编辑·播放中·已暂停 / 缩放）；渲染设置是独立浮窗（不参与默认停靠，默认浮在主视口右上方，可通过「设置 → 渲染设置」开关并拖拽到停靠区外）；
- **动作表** `EditorActionTable`（`editor/core/EditorActions.*`）一处定义，菜单 / 工具栏 / 快捷键共用：Ctrl+N/O/S/Shift+S、Ctrl+Z/Y（Ctrl+Shift+Z 重做）、Ctrl+D、Delete、F5/F6/F10/Shift+F5、F 聚焦；快捷键在 `OnEvent` 处理，`WantCaptureKeyboard/WantTextInput` 或模态框打开时不触发；
- **输入门控**（M4.1）：ImGui 捕获键盘/鼠标时 `OnEvent` 吞掉输入事件；文本框激活（`WantTextInput`）时 `OnUpdate` 对账 `input.SetEnabled(false)`，退出恢复，`OnDetach` 兜底恢复；
- 八块面板：
  - **层级**：搜索框（过滤 + 命中路径自动展开）、拖拽改父（保持世界位置、拒绝挂到后代、一步撤销，拖到空白 = 设为根）、创建 / 复制 / 删除 / 改名 / 右键「设为根」；
  - **检视**：Transform 与内置组件全字段可编辑（一次拖拽 = 一条撤销）、组件添加/移除、名称/启用状态、纹理路径「使用所选」、`SpriteRenderer` 32×32 纹理缩略图；`Terrain` 组件显示资产路径（只读）、覆盖 tile 数/米数、`tileMin/tileMax` 范围输入（中途修改即时生效：扩大在资产中新增填平 0 的 tile 并随保存写盘，缩小立即移除多余瓦片但资产数据保留，可撤销）与 `gridOffset` 提示；
  - **场景视图**：网格（自适应细分）+ 相机平移/缩放/`F` 聚焦/重置、顶部播放控制条、左键旋转 OBB 拾取 + 拖动 + 选中框、空白清选中；
  - **项目**：懒加载目录树、递归搜索框、右键「引用到选中实体」（写入选中实体的 `SpriteRenderer.texturePath`，可撤销）、双击 `.scene` 打开、另存为后自动刷新；
  - **控制台**：实时日志 Sink 4096 条 + 级别过滤/清空/自动滚动 + 命令输入（`help`、`edit.*`、`scene`、`play/pause/resume/step/stop`、`prof [on|off|save|reset|render]`、`quit` 等；`prof render` 由编辑器宿主注入回调，打印最近一帧 3D 渲染统计）；
  - **渲染设置**（M15.6 修订，独立浮窗）：由顶栏「设置 → 渲染设置」开关，默认隐藏；整合六档调试视图单选（完全受光 / 法线 / 深度 / 阴影级联 / 光源范围 / 过绘制）、阴影设置（级联距离 / 切分 λ / 混合带 / Shadow 调试 / 级联分界带 / 三项 bias + 「恢复默认」按钮；三项 bias 全为 0 时橙色提示「受光面会出现阴影痤疮黑斑」）、后处理链设置（总开关 / MSAA / Bloom·Tonemap·调色·FXAA 开关与全部参数）、场景视图相机（FOV / 近裁剪 / 远裁剪 / 轨道最远距离 + 恢复默认，仅影响编辑器 3D 场景视图，不影响场景 `Camera` 组件；兼容 Unity Scene 视图的 Clipping Planes / Dynamic Clipping 思路）、GPU 逐 pass 计时条（阴影 / 主场景 / 后处理 / 合计 + CPU 帧均值）、绘制计数（draw / 三角 / 合批前提交 / 实例化 / 选光拆分 / 遮罩 / 半透明 / 阴影预通道）、后处理与资源（后处理链与 MSAA pass、管线缓存〔VK 显示条数与逐出，GL 显示「不适用（GL 状态机）」〕、UBO 上传字节）；窗口默认以浮动窗口出现在主视口右上，可拖拽标题栏到任意位置（停靠区外）；原场景视图内的阴影/后处理/调试视图设置行与原底部「渲染调试」页签已移除整合于此；
  - **流送**（M16.5，R2.4 起为调试浮窗）：由顶栏「调试 → 流送」开关，默认隐藏不自动弹出；cell 状态网格（灰=未加载 / 黄=加载挂载中 / 绿=已挂载 / 橙=卸载中；白框=常驻 pin、蓝框=锚点 cell、红点=脏；悬停看坐标/状态/环距离/计时），流送统计（六态计数 / 队列深度 / 本帧与峰值 / 累计 / 运行态），流送参数滑条（加载环 / 卸载环 / 卸载延迟 / 每帧实体·GPU·收包预算）+ 保守/默认/激进预设，改动实时 `WorldHost::SetConfig` 并随 `editor.settings.json` 的 `world` 段持久化；
  - **地形**（M17，独立浮窗；R2.4 起绑定选中实体）：由顶栏「视图 → 地形」开关，仅在选中带 `Terrain` 组件的实体时可用（否则提示「未选中带 Terrain 组件的实体」）；启用地形编辑（3D 视图左键拖动雕刻，Alt+左键旋转视角，Esc 取消、Ctrl+Z 撤销）、五笔刷（抬高 / 降低 / 平滑 / 压平 / 绘制层）与半径/强度/压平目标/绘制层，参数自动随 `editor.settings.json` 的 `terrain` 段持久化并提供「恢复默认笔刷参数」；4 层材质路径与 uvScale 应用到地形资产全部 tile；16bit 灰度 PNG 高度图导入并生成世界；显示命中 tile/世界格/坐标/高度、资产路径与 gridOffset、驻留/总数与脏 tile 数。
- **状态持久化**（M4.4 / M15 / M16.5 / M17.6 / R2 验收修复）：`imgui.ini`（布局与渲染设置/世界/地形浮窗位置/大小）+ `editor.settings.json`（`lastScene`、`camera{x,y,zoom}`、`openPanels` 八项（含 `renderSettings`、`world` 与 `terrain`，默认 `false`）、`post` 后处理链参数、`shadows` 阴影参数、`render.debugView` 调试档位、`world{loadRadius,unloadRadius,unloadDelaySec,entitiesPerFrame,gpuResourcesPerFrame,packagesPerFrame}` 流送参数、`terrain{brush,radius,strength,flattenHeight,flattenUseSampledHeight,layerIndex}` 笔刷参数、`sceneCamera{fov,near,far,orbitMaxDistance}` 编辑器场景相机参数），退出时写出、启动时恢复（越界值钳制）；默认写 exe 同目录，带 `--project` 时写 `<项目>/.editor/`；两者已在 `.gitignore`；
- 撤销栈：`UndoStack`（`Execute`/`Push` 双入口、`Revision` 驱动 Dirty、深度 256）+ 命令（`ComponentFieldCommand`、`SceneStructureCommand`、`EntityNameCommand`、`EntityActiveCommand`、`TransformCommand`）；
- 文件：保存（Ctrl+S）、另存为（Ctrl+Shift+S，内置模态框）、打开（Ctrl+O，内置场景列表模态框）、新建（Ctrl+N，脏态确认）、重新加载；中文 UTF-8 路径可读写；
- 播放模式：`PlayModeController` 进入播放时 `SaveToString` 快照，仅 `Playing` 时调 `Scene::Update`，停止用快照回滚并清选中/撤销栈（保留播放前 Dirty）；播放期面板「允许看、禁止改」；
- 中文字体 `assets/fonts/NotoSansSC-Regular.otf`（加载失败时回退 ImGui 默认字体并 WARN）；
- 不挂 `ConsoleLayer`，命令在控制台面板里输入；`editor/core/` 不依赖 imgui/SDL/GL，只有 `editor/ui/` 接触 ImGui；
- 编辑器对引擎的接口：`IWindow::SetRawEventListener`（原始事件旁路）、`IWindow::GLContextHandle`（GL 上下文句柄）、
  `ITexture::NativeId`（原生纹理名）、`FileSystem::ListDirectory`（目录枚举）、`FileSystem::Exists`、`Log::AddSink/RemoveSink`（日志接收器）、
  `Scene::RefreshTransforms/FlushPendingDestroy`、`SceneSerializer::CreateComponent/ComponentTypeNames`；引擎侧的读写修复仅 `FileSystem` UTF-8 路径与 `WriteText`、`SceneSerializer::Save`。当时的宿主层（`GSEngineShell`）零改动；该宿主现已移出解决方案。

接入方式（一个 Layer 里就能跑）：

```cpp
ImGui_ImplSDL3_InitForOpenGL(window, glContext);
ImGui_ImplOpenGL3_Init("#version 330 core");
// 每帧：ImGui_ImplOpenGL3_NewFrame(); ImGui_ImplSDL3_NewFrame(); ImGui::NewFrame(); ... ImGui::Render();
```

> 注意：引擎游戏主渲染走虚拟分辨率 + 整数倍呈现；编辑器用 `virtualWidth=virtualHeight=0` 直接画窗口默认帧缓冲，
> 场景视图另建一张离屏 FBO 贴进面板（`ImGui::Image` 翻 V 后显示），互不干扰。

---

## 游戏工程隔离与项目管理器（M0–M4）

**单向流水：引擎仓库 → 不可变 SDK 快照 → 游戏工程**，不存在从项目反向写入引擎的通道。

```
D:/GSEngine/            引擎仓库（本仓；含 template/、tools/；不进快照的源码之外内容）
   └─ tools/export_sdk.ps1 -EngineDir D:/GSEngine -SdkRepo D:/GSEngine/gs-sdk
          └→ gs-sdk/<commit7>/    只读语义的快照（public 头/白名单 third_party/lib/DLL/assets
                                    + bin/x64/<Cfg>/GSEngineEditor.exe 编辑器 + sdk.json SHA256 表）
                                    + registry.json（版本表，不进 git）
D:/games/<项目>/         游戏工程（project.json / *.slnx / *.vcxproj / src / assets / build）
   └─ project.json.sdk = "gs-sdk://<commit7>"（共享）或 "local://engine-sdk"（embed 快照随项目）
```

- **发布 SDK**：`tools/export_sdk.ps1`（默认 `-Config Both`；脏工作区默认拒绝，需 `-AllowDirty` 并记 `dirty=true`；同版本拒绝覆盖，需 `-Force`；`-SkipBuild` 复用已有 lib/编辑器 exe，`-SkipEditor` 仅调试用：产出不含编辑器的快照 `hasEditor=false`）；打包、include 边界自检、SHA256 由 `tools/sdk_pack.py` 完成（需要 PATH 中有 Python 3 与 git）。必需公开头白名单（`REQUIRED_PUBLIC_HEADERS`）含 `foundation/World/*.h`、`framework/World/WorldHost.h`、`foundation/Terrain/{TerrainTile,TerrainCodec,TerrainLod}.h` 与 `framework/Terrain/TerrainSystem.h`，缺失即拒发（退出码 4）。产物落在 `D:/GSEngine/gs-sdk/`（已 gitignore）。快照自带编辑器（`bin/x64/<Cfg>/GSEngineEditor.exe` + 同目录 `SDL3.dll`），dirty 约束覆盖 `src third_party assets editor tools *.vcxproj *.filters *.slnx`。
- **编辑器版本绑定**：管理器「启动编辑器」优先用项目自己 SDK 快照内的编辑器（`[快照 <ver>]` / `[embed <ver>]`），旧快照不含编辑器或 SDK 解析失败时回退全局兜底 `editorExe` 并弹二次确认（`[全局兜底]`）；`GSEngineEditor.exe --version` 输出 `GSEngineEditor <commit7>`，设置页「检测编辑器版本」对选中项目实际将使用的编辑器（快照内 exe，或回退时的兜底 exe）与项目 SDK 做诊断比对。详见 `docs/编辑器版本绑定方案计划书.md`、`log/版本管理器优化.md`。
- **SDK 升级迁移（P5）**：项目页每行「升级 SDK...」按新旧快照 `sdk.json` 的 SHA256 清单出差异报告（新增提示 / 头文件变化·库·编辑器·资源变化警告 / 头文件删除高危标红）；仅支持低 → 高（目标晚于当前按 registry `buildDate` 判定），同版本提示无需迁移，高 → 低被红字拦截并说明机制原因。迁移前自动备份（项目根目录自身含 `.git` 时建 `migrate/<target>` 分支，否则 `project.json` 与含 `<GSSDK_DIR>` 的 vcxproj 原文备份到 `<项目>/.editor/migration-backup/`）；共享项目改写 `project.json.sdk` 与 `<GSSDK_DIR>`，embed 项目整目录只读重导出 `engine-sdk`；清 `build/obj` 后 `tools/vcxproj_build.py -c Debug` 编译验证，失败自动回滚。SDK 页选中版本显示引用项目数与「批量升级...」（逐项目可升级/跳过，串行执行、独立备份与回滚；不含 embed 项目）。
- **创建项目**：`tools/create_project.ps1 -Name <名> -Location <目录> [-Template <模板id>] [-SdkVersion <版本>] [-Embed] [-GitInit]`；也可用管理器「新建项目」页（模板下拉：`基础游戏模板 game-template` / `JRPG 框架模板 jrpg-template`）。默认模板 `game-template`，默认位置 `D:/games`，可任意改；生成物中 SDK 引用只出现在 vcxproj 的 `<GSSDK_DIR>` 一行（同盘相对、跨盘绝对；JRPG 模板的 `tests/Tests.vcxproj` 另有一行按 tests 目录求值）与 project.json 的 `sdk`。模板目录布局 `template/<目录>/template.json`（按 `id` 匹配 `-Template`，管理器新建页动态读取）。`jrpg-template` 为纯项目侧资产（不改引擎源码）：落地 `src/{core,systems,game,tools}` + `tests/` 目录规范、F0 全套骨架（`GameContext` / `EventBus` / `LogicClock` / `Rng` / `GameStateStack` / `SaveManager+ISaveFragment` / `TableLoader` / `Registry<T>`）与不依赖 `src/game` 的无头测试工程（`Tests.vcxproj`）；十类表 schema 与数据由项目自建，模板不预置。
- **项目管理器**：启动 `x64/<Config>/GSEngineManager.exe`（四页签：项目 / 新建项目 / 引擎版本 / 设置）；全局状态写 exe 同目录 `manager.settings.json`、`recent_projects.json`、`manager.imgui.ini`，绝对路径只集中在这份设置里。启动编辑器时传 `"<编辑器exe>" "--project=<项目根>" "--open=<启动场景>" --api=<editorApi>`（`manager.settings.json` 的 `editorApi` 默认 `opengl`，可在项目页顶部「编辑器后端」或设置页切 `vulkan` / `auto`），**不再注入 `GS_ASSETS`**；项目页每行「删除...」经确认弹窗后连同本地项目目录（含 embed 的只读 `engine-sdk`）一并删除。
- **编辑器项目模式**：`GSEngineEditor.exe --project=<项目根> [--open=<scene>] [--api=opengl|vulkan|auto]`（默认 `opengl`）；资源根与保存路径落在项目内，状态写 `<项目>/.editor/`（已由模板 `.gitignore.tmpl` 忽略）。无 `--project` 启动行为与旧版一致。
- **依赖边界**：`manager/core/` 只依赖引擎 `core/Log`、`platform/FileSystem`、nlohmann 与标准库（不 include imgui，可脱离窗口单测）；`manager/ui/` 才接触 ImGui；`editor/core/` 同样不依赖 imgui/SDL/GL；`src/` 仅在 `assets/AssetPaths.cpp` 的 `GetEnv` 改用 Win32 `GetEnvironmentVariableW`（使进程内 `SetEnvironmentVariableW` 的 `GS_ASSETS` 生效）。
- 方案与验收记录：`docs/游戏工程隔离方案计划书.md`、`log/项目管理器.md`（M0–M4 逐阶段构建/探针/界面走查证据与偏离项）、关键截图 `log/shots_manager/`。

---

## 资源要求（少一样就少一块画面）

| 文件 | 缺了会怎样 |
|---|---|
| `assets/shaders/gl/sprite.vert` + `.frag`（OpenGL） | `Renderer2DFactory` 直接失败，画面全黑并打错误日志 |
| `assets/shaders/vk/sprite.vert.spv` + `.frag.spv`（Vulkan） | 同上（Vulkan 后端只吃 SPIR-V；`tools/compile_shaders.bat` 重新生成） |
| `assets/shaders/gl/mesh.vert` + `.frag`（OpenGL） | `CreateMeshRenderer()` 失败返回 nullptr，3D 画面不可用（2D 不受影响） |
| `assets/shaders/vk/mesh.vert.spv` + `.frag.spv`（Vulkan） | 同上（`tools/compile_shaders.bat` 重新生成） |
| `assets/textures/ui_atlas.png` | UI 面板/光标/九宫格画不出来 |
| `assets/fonts/gui/noto16.fnt` + `.png` | 控制台与 UI 文本一个字都没有（`pixel8` 只有 ASCII，不能画中文） |
| `assets/fonts/NotoSansSC-Regular.otf` | 仅影响编辑器：ImGui 回退默认字体，界面中文显示为问号（仍可运行） |
| `assets/scenes/demo.scene` | 仅影响编辑器：首次启动没有可打开的样例场景，回退为空场景（仍可运行） |
| `assets/data/input.json` | 按键映射为空，所有 `InputAction` 都读不到 |
| `assets/data/audio.json` | 只影响"按名字播放"；可以完全不提供，改用路径直接播 |
| `third_party/licenses/box2d.txt` | 仅影响合规发布：缺失 Box2D v3.2.0（MIT）许可与版权声明（不影响编译运行） |
| `third_party/licenses/jolt.txt` | 仅影响合规发布：缺失 Jolt Physics 5.7.0（MIT）许可与版权声明（不影响编译运行） |

> 字体说明：`noto16` 是用 `tools/bake_bmfont.py` 从 OFL 授权的 Noto Sans SC 烘焙出的**位图产物**，
> 运行时不依赖字体库；旧的 `yahei16`（系统字体烘焙、有商用授权风险）已删除。

---

## 两条约定（继承自母工程，别推翻）

1. **SDL 只出现在 `platform/backend/`，glad 只出现在 `render/backend/gl/`，Vulkan 只出现在 `render/backend/vk/`。** 其它层拿到的是接口
   （`IWindow` / `IInput` / `IDevice` / `IShader` / `ITexture` / `IRenderer2D` / `IRenderer3D`），换后端不用动上层。
2. **`render/` 层不读文件。** 着色器源码由调用方传入——这样渲染器能脱离磁盘单测。
   跨后端着色器由 `assets/ShaderLibrary` 按当前激活后端读取（GL → `shaders/gl/`，VK → `shaders/vk/*.spv`）。

图形后端的切换是**启动期**行为：`AppConfig.api` 默认 `Auto`（优先 Vulkan，初始化失败回退 OpenGL），
下游宿主可用命令行 `--api=auto|vulkan|opengl` 覆盖；不支持运行中热切。
编辑器支持 `--api=gl|vulkan|auto`（默认 GL；管理器设置 `editorApi` 决定启动编辑器时传入的值），
Vulkan 后端在编辑器中已打通 2D/3D/3D UI 与 ImGui 界面（含交换链重建）。

命名空间是 `gs`（2026-12-18 由历史命名 `eva` 整体替换）。下游宿主工程与引擎共用同一个命名空间，
这样写 `gs::Application` 时不用再切上下文。

---

## 3D 渲染

3D 与 2D 是两套**互相独立**的接口与实现，但共享同一套基础设施（着色器双轨库、纹理、缓冲、离屏 FBO、Presenter、后端切换）。
上层只依赖 `src/render/` 的公共抽象，不感知当前是 OpenGL 还是 Vulkan：

- 接口：`Camera3D`（透视相机，GL 约定，Vulkan 的坐标修正集中在 `VKRenderer3D` 一处）、`IRenderer3D`（`BeginScene / DrawMesh / EndScene / Stats / IsValid` / `SetBatching`）、
  `Mesh`（顶点 `position + normal + uv` 32 字节，程序化 `MakeBoxMeshData` / `MakePlaneMeshData`）、`CreateRenderer3D(source[, instancedSource])` 公共工厂，
  以及 `src/foundation/Renderer3DFactory.h` 的 `CreateMeshRenderer()`（自动加载 `mesh` / `mesh_instanced` 着色器）。
- MVP 能力：深度测试（`FramebufferDesc::depth = true` + `IFramebuffer::ClearDepth()`）、贴图 × 颜色 tint；单方向光 Lambert 的旧表达式保留为兼容路径（`LightStack.stackEnabled=false` 时逐位对齐旧画面），两个后端（`GLRenderer3D` / `VKRenderer3D`）行为一致。仍不含 PBR、骨骼动画与点光阴影。
- **统一光照与光源家族（M15.1–M15.2）**：场景光照由 `AmbientLight`（半球天光 + 雾 + 曝光）与 `Light` 组件（`lightType` = `sun` / `point` / `spot`）描述；`foundation/Lighting/LightingAssembler` 每帧组装 `LightStack`（太阳 1 + 本地光库 64 盏），`BuildLightingUbo` 打包为 **5120 B** 的 `LightingBlock` UBO（`glGetUniformBlockIndex` / VK set1 binding0）。每物体经 `render/LightSelection.h` 选最多 K 盏（K 由设备 push constant 上限探测：`clamp((maxPush-128)/16, 4, 7)`，本机 7；GL 固定 3），选光只依赖物体世界位置与光库参数（相机微移不换光）；`receiveLight=false` 走自发光直出、跳过光照与雾。雾支持 `linear` / `exponential`（`AmbientLight` 的 `fogMode / fogColor / fogStart / fogEnd / fogDensity`）。
- **级联阴影（M15.3）**：`foundation/Lighting/CascadedShadow` 负责 4 级联 log-blend 切分、视锥包围球、texel 吸附与光空间矩阵（`ApplyToLightStack`）；GL 用逐层深度 FBO / VK 用深度 renderpass + `SuspendActivePass/ResumeSuspendedPass` 共享主 pass；4 个 mesh frag 接入 `sampler2DArrayShadow` + 3×3 PCF + 级联混合 + 斜率 bias；聚光阴影图集最多 8 层（`kMaxSpotShadows`）；参数默认 `maxDistance=40 / splitLambda=0.75 / blendFraction=0.1 / depthBias=0.0012 / slopeBias=0.0025 / normalBias=0.02`；三项 bias 全为 0 时受光面会因无自阴影保护出现阴影痤疮（shadow acne）暗斑，级联距离越大（texel 越粗）越明显，渲染设置浮窗阴影段的「恢复默认」按钮可一键还原。
- **三队列与 alpha test（M15.4）**：`render/RenderQueue.h` 把提交分为 不透明 / `alphaTest` / 半透明（远→近排序）三队列；`render/Material.h` 的 `MaterialDesc` 统管 blend / depthTest / depthWrite / cull 与 `alphaCutoff`；VK 管线缓存按完整状态 key 建管线（LRU 上限 256，逐出数可观测），GL 用 `ApplyPipelineState` 状态机；阴影预通道跳过半透明与 alpha test 遮挡体。
- **HDR + MSAA + 后处理链（M15.5）**：`render/PostProcess.h` 以数据描述效果序列（默认顺序 Bloom → ACES Tonemap → ColorGrading → FXAA，默认全开 = 4 步 12 个全屏 pass；Bloom 4 级降/3 级升 + prefilter + combine）；`NormalizeMsaaSamples` 支持 1x / 2x / 4x。场景先画进 RGBA16F HDR 目标（GL 多重采样 renderbuffer `glBlitFramebuffer` resolve / VK resolve attachment），再 ping/pong 全屏 pass，末尾 present 写回调用方目标；`PostChainDesc.enabled=false` 时完整走旧 LDR 路径（逐位回归基线）。所有参数经 `SanitizePostChain` 钳制（NaN/inf 回落默认）。编辑器「设置 → 渲染设置」浮窗内的后处理段（总开关 / MSAA / 四效果勾选与参数）对应 `editor.settings.json` 的 `"post"` 段。
- **观测与调试（M15.6）**：`render/RenderDebug.h` 定义六档 `RenderDebugView`（完全受光 / 法线 / 深度 / 阴影级联 / 光源范围 / 过绘制），宿主经 `LightStack.debugView`（→ UBO `misc.w`）与 `debugDepthRange`（→ `fogParams.w`，默认 40 m）下发；法线 / 深度 / 过绘制走着色器诊断分支并跳过阴影预通道与后处理链（过绘制逐 draw 覆盖为加性混合 + 关深度测试/写 + 关剔除，每片元 `vec3(0.1)`）；阴影级联复用 `SetDebugShadowView` 四象限通路；光源范围为编辑器 DebugDraw3D 叠加全部光源线框。`Renderer3DStats` 追加 `gpuTimingActive / gpuShadowMs / gpuSceneMs / gpuPostMs / gpuTotalMs`（GL `GL_TIME_ELAPSED` 双槽查询、VK 时间戳查询池双槽，异步读回 1–2 帧延迟）、`shadowDrawCalls / shadowTriangles`、`uboUploadBytes`、`debugView`。编辑器顶栏「设置 → 渲染设置」打开独立浮窗（`RenderSettingsPanel`，整合六档单选、阴影/后处理设置、GPU 逐 pass 毫秒条与全部计数；不参与默认停靠，可拖拽到停靠区外）；控制台 `prof render` 打印最近一帧 3D 统计（由宿主 `RegisterProfilerCommands` 注入回调）；`"render":{"debugView":0..5}` 与 `openPanels.renderSettings` 进 `editor.settings.json` 持久化（非法值回落 0，窗口可见性默认 `false`）。
- **地形夹具与开放世界验收靶（M15.6）**：`foundation/TerrainFixture.{h,cpp}` 提供 512×512 顶点（511² 四边形 = 522,242 三角形）、世界 64 m（X/Z ∈ [-32,32]）的确定性解析高度场（起伏丘陵 + 北侧山脊 + 聚光洞穴盆地 (-11,-7) + 外缘环唇 + 远南缓坡 + 半径 5 m 中央平地广场，`TerrainHeight` / `TerrainNormal` / `MakeTerrainMeshData`）；`MeshRenderer::Primitive::Terrain`（图元名 `"terrain"`）由 `PrimitiveMeshCache::Terrain()` 共享 GPU 网格。`assets/scenes/demo_lighting.scene`（27 实体）定稿为开放世界验收靶与 M16/M17 回归基准（地形 + 角色 + 聚光洞穴 + 岩石拱门 + 木箱 + 指数雾 + 太阳级联阴影）。
- **模型导入（M10）**：`src/assets/loaders/` 下 `IModelLoader` + 注册表（OBJ 自研解析、glTF 2.0 / GLB 走 `third_party/include/cgltf/cgltf.h` 单头），
  统一产出 `ModelData`（多子网格 / 材质 / AABB）；旁置 `<model>.import.json` 控制 `scale / normals / flipV`（对齐 Unity Model Importer 的"导入设置与资产分离"）。
  `foundation::ModelCache` 按路径缓存 GPU 聚合 `render::Model`（外部贴图走 `ResourceManager`、内嵌贴图走 `LoadTextureFromImage`），返回稳定非拥有指针；
  `MeshRenderer.modelPath` 进存档，宿主回填 `model`，`Scene::CollectDrawables` 按子网格展开 `MeshDrawItem`，3D 拾取与选中框改用模型 AABB。
- **自动合批（M11）**：`DrawMesh` 只入队，`EndScene` 时 `MeshBatchBuilder` 按 `(mesh*, texture*)` 分组（保持首次出现顺序、单批上限 4096），
  ≥2 实例走实例化管线（GL `glDrawElementsInstanced` + `glVertexAttribDivisor`；VK binding 1 `VK_VERTEX_INPUT_RATE_INSTANCE` + `firstInstance`），
  单实例仍走原逐物体管线；`SetBatching(false)` 可整关用于对照。统计新增 `submittedDraws / instancedDraws / instancesDrawn / savedDraws`，
  `drawCalls` 语义保持"实际 GPU draw 次数"。对齐 Unity 的 GPU Instancing / SRP Batcher 思路（相同材质→按状态分组），本期不含显式批量提交与静态合批。
- 3D 需要带深度的离屏目标：`AppConfig{ .virtualWidth = 1280, .virtualHeight = 720, .depthBuffer = true }`；
  同一个 FBO 里先 3D 后 2D（HUD/文字）时，2D 管线不参与深度测试，状态互不污染。
- 示例层：历史示例 `shell/Scene3DLayer`（旋转立方体 + 棋盘格地面 + 漂浮块 + 2D HUD，原由 `GSEngineShell.exe --scene=3d` 启动）
  保留在磁盘但已随 Shell 工程移出解决方案；3D 接口与两个后端的实现都在引擎库里，下游工程可直接自建 Layer 复现。

```cpp
// 创建（任何激活后端下都可用；失败返回 nullptr，只影响 3D）
auto renderer3d = gs::CreateMeshRenderer();
auto box = gs::Mesh::Create(gs::MakeBoxMeshData({1.0f, 1.0f, 1.0f}));

// 每帧（Application 已 Bind 离屏目标）
ctx.device.Clear();
ctx.framebuffer->ClearDepth();
renderer3d->BeginScene(camera3d);
renderer3d->DrawMesh(*box, model, /*texture=*/nullptr, /*tint=*/{1.0f, 0.9f, 0.75f, 1.0f});
renderer3d->EndScene();   // 之后照常 BeginScene(Camera2D) 画 2D HUD
```

导入模型与自动合批（默认开启，上层无需改动）：

```cpp
gs::RegisterBuiltinModelLoaders();                       // 只需一次；重复调用幂等
const gs::Model* model = gs::ModelCache::Load("models/cube.glb", ctx.resources);
for (const gs::ModelPart& part : model->Parts()) {
    renderer3d->DrawMesh(*part.mesh, world * part.localTransform,
                         model->Materials()[part.materialIndex].texture, tint);
}
renderer3d->EndScene();                                  // 此处统一规划批次并一次性上传实例数据
// renderer3d->SetBatching(false);                      // 对照基线：逐物体提交
// 退出顺序：ModelCache::Clear() → ResourceManager::Clear() → 图形后端销毁
```

## 场景与流送（M16 / R2）

**cell 16 m 的世界分块 + 流式挂载 + 地形组件化**（`foundation/World/` 数据与调度、`framework/World/WorldHost` 宿主胶水、`framework/Terrain/` 地形组件与资产；R2 详细设计与每阶段记录见 `log/地形组件改进.md`）：

- **地形组件（R2）**：地形不再是宿主内部实体，而是场景里带 `Terrain` 组件的普通实体（`{"asset":"terrains/<名>","min":[x,y],"max":[x,y],"off":[x,y]}`，`assetPath` 指向 `assets/terrains/<名>/terrain.json + c_<x>_<y>.bin` 资产目录）；`TerrainSystem` 由组件派生 `terrain_chunk` 渲染块（uid=0、tag=`terrain_chunk`、挂在地形实体下、不序列化）；grid 平移走 `gridOffset`（Transform 吸附 16 m 网格，旋转/缩放锁定，撤销命令 `TerrainMoveCommand`）；编辑器默认关流送（全驻留），`--rendercheck-world`/`--worldwalk` 显式开启流送保留回归覆盖。
- **世界数据**：`.world` 清单（JSON，`WorldIndex`；cell 按 (y, x) 排序）+ `cells/c_<x>_<y>.gsc` 包（`GSCP` 头 + 段表：`ENTITIES` / `TERRAIN`，预留 `LIGHTMAP` / `PROBES`）。静态实体（含 Terrain 组件实体）按父子子树根的世界中心归 cell，跨 cell 上浮并 WARN；包内实体保留 `_uid`，`world_cell` / `terrain_chunk` 为宿主内部实体（uid=0，不参与拾取/编辑）。旧包（cell 含 TERRAIN 段）只读兼容：打开时离线抽取为 `assets/terrains/<世界名>/` 资产并注入 1 个地形实体；保存不再写 TERRAIN 段。`world.pack` 扫描场景 Terrain 组件：资源根内资产直接引用，根外资产复制到 `<世界>/terrains/<名>/` 并改写实体引用；cell 包只写 ENTITIES 段。
- **流送核心**：`StreamScheduler` 六态（Unloaded / IoInFlight / Decoded / Mounting / Mounted / Unloading）+ 迟滞环（加载环 3 / 卸载环 4 / 延迟 1.5 s）+ 三预算（每帧实体 / GPU 资源 / 包；默认 256 / 64 / 8）；`CellIO` 后台 worker 读包；`WorldHost` 每帧 `Update(anchor, dt)` 驱动挂载/卸载、自动脏追踪（`SyncAfterEdit`）、选中/脏 cell 常驻（pinned，不卸载）、`Save` 只重写脏 cell（未脏包逐字节不变，新 cell 追加清单）、`OnSceneRebuilt` 处理撤销/播放停止后的整场重挂。
- **统一打开入口（R2.4）**：文件 → 打开（Ctrl+O）列表同时列出 `assets/scenes/*.scene` 与 `assets/worlds/*/*.world`，按扩展名分派；`.world` 打开即建空场景 + `WorldHost` 流送挂载（实体侧全挂载预设，实体按 cell 挂载）；`.scene` 直接加载场景文件；两者层级/拾取/撤销/保存行为一致。`--world=<世界名|路径>` 与 `world.open` 保留为兼容别名。旧「世界模式」布尔已删除。
- **地形创建与编辑（R2.4）**：层级面板「＋ 地形」或右键「地形（Terrain）…」→ 输入名称/宽高（tile 数 1..16）/初始高度 → 生成 `assets/terrains/<名>/` 资产 + 实体 + 组件并选中；选中带 Terrain 组件的实体后「视图 → 地形」面板可用（默认不自动弹出）：五笔刷（抬高 / 降低 / 平滑 / 压平 / 绘制层）、半径/强度/压平目标/绘制层、4 层材质应用到全部 tile、16bit 灰度 PNG 高度图导入；3D 视图左键雕刻，Alt+左键旋转视角，Esc 取消，Ctrl+Z 撤销。地形实体可改名、可禁用、可删除（删实体不删资产文件并 WARN）；gizmo 仅平移轴，拖动/数值吸附 16 m 网格换算 `gridOffset`（`TerrainMoveCommand` 可撤销）。
- **流送调试浮窗**：顶栏「调试 → 流送」开关（默认隐藏，不随打开世界自动弹出）；cell 状态网格（灰=未加载 / 黄=加载挂载中 / 绿=已挂载 / 橙=卸载中；白框=常驻 pin、蓝框=锚点 cell、红点=脏；悬停看坐标/状态/环距离/计时），流送统计（六态计数 / 队列深度 / 本帧与峰值 / 累计 / 运行态），流送参数滑条（加载环 / 卸载环 / 卸载延迟 / 每帧实体·GPU·收包预算）+ 保守/默认/激进预设，改动实时 `WorldHost::SetConfig` 并随 `editor.settings.json` 的 `world` 段持久化。
- **编辑器文件语义**：Ctrl+S 保存当前场景（`.world` 时串联世界实体脏 cell + 地形资产脏 tile；`.scene` 时串联场景 JSON + 地形资产脏 tile）；`.world` 下另存为禁用（用 `world.save` 写回当前世界）；控制台 `world.open <世界名|路径>`、`world.save`、`world.close`、`world.pack [输出目录] [世界名]`（当前场景打包为世界）、`world.gen`（旧夹具生成 `world_demo`）；无头 `--pack-world=<scene> --pack-out=<dir> --pack-name=<name>`、`--extract-terrain=<world> [--extract-out=<dir> --extract-name=<name>]`（旧包地形资产抽取）。
- **观测**：底部状态栏在世界上下文追加「世界 挂载 N/总 加载 N 卸载 N 脏 N」与地形脏 tile 数；控制台 `prof world` 打印世界名 / 锚点 cell / 帧号 / 流送配置 / 六态计数 / 队列深度 / 本帧与峰值 / 累计 / 运行态 + 地形 LOD 统计（`editor/core/WorldReport`）。
- **编辑**：移动/增删/改字段 → 所属 cell 自动标脏并常驻；跨 cell 移动新旧 cell 都标脏；结构撤销/重做与播放开始/停止走 `OnSceneRebuilt` 重挂（播放期冻结流送）；地形雕刻/平移写地形资产脏 tile（保存时 `SaveDirtyAssets` 落盘）并刷新 chunk。
- **回归工具**：`--rendercheck=<scene>` / `--rendercheck-world=<world>` 逐位帧哈希（`tools/rendercheck.ps1`；纯 `.scene` 含 Terrain 组件时同样等地形驻留收敛）；无头自测 `--selftest=world|terrain|stream|edit|r2|all`；`--worldwalk[=<秒>]` 世界穿越走查（`tools/worldwalk.ps1` 默认对 `world_demo` 跑 Release GL 60 s，校验 超50ms=0 / IO·挂载失败=0 / 末态 mounted>0 / 0 ERROR / 0 慢帧 WARN，任一不满足返回 1；`-Backends opengl,vulkan`、`-OutDir` 可选）。
- **流送验收靶（M16.6 定稿；M17 终态基线见下；R2 重打包后逐位不变）**：`world_demo` + `tools/worldwalk.ps1` 穿越走查 + `rendercheck.ps1` 世界项。M16.6 定稿基线为 GL `4EDA085A63FCB21C` / VK `41A1F96FA57D53C4`（与 `scenes/demo_lighting.scene` 同后端逐位一致）；M17 改造后 `world_demo` 终态基线更新为 GL `059F2708967683AE` / VK `99E1AFF2B7CD7EE9`（7 场景与 `demo_models` 世界逐位不变，变化来自 M17.4 地形层材质路径及用户验收编辑），详见 `log/新增地形编辑器.md` §7.2；R2.3.4 重打包（`scenes/world_demo.scene` → 新格式 `worlds/world_demo/`，无 TERRAIN 段、地形实体写入 ENTITIES）后双后端哈希逐位不变，旧包保留为 `worlds/world_demo_legacy/` 迁移回归样本（首开自动抽取 `assets/terrains/world_demo_legacy/`）；R2 验收修复后（2026-12-30）`world_demo` 基线更新为 GL `969B4C1AD2D68C5E` / VK `C59F82527BF260B1`（变化来自背面法线翻转 `mesh.frag` 与地形层贴图改 `Linear/Repeat/Mipmap` 平铺；7 场景与 `demo_models` 逐位不变，`-Lod0` 同哈希），详见 `log/地形组件改进.md`。
- **验收资产**：`assets/worlds/world_demo/`（8×8 cell 地形世界，`scenes/world_demo.scene` 新格式打包；源地形资产 `assets/terrains/world_demo/`）、`assets/worlds/world_demo_legacy/`（R2 迁移样本，旧格式 TERRAIN 段）、`assets/worlds/demo_models/`（64 cell 纯实体世界，`scenes/demo_models.scene` 打包）、`assets/worlds/terrain_layers/`（M17 两层权重贴图演示世界）、`assets/worlds/heightmap_world/`（M17 高度图导入演示世界，16×16 tile 含负 cell）。

---

## 地形系统（M17）

**cell 级高度场地形（1 tile = 1 cell = 16 m，17×17 顶点 / 1 m pitch）+ LOD + 五笔刷编辑 + 4 层权重贴图 + 高度图导入 + 静态凹网格物理**（详细设计与每阶段验收见 `log/新增地形编辑器.md`）：

- **数据 v2**：`foundation/Terrain/TerrainTile` + `TerrainCodec`；每 tile 17×17 f32 高度、17×17×4 u8 层权重、≤4 层 `{texturePath, uvScale}`、`tint/receiveLight`；TERRAIN 段固定 68 B 头 + 4 路径/uvScale + 1156 B 高度 + 1156 B 权重（小端、确定性），坏数据严格拒载；v1 旧 patch 只读迁移（高度双线性重采样到 17×17，材质映射 layer0）。行→+Z、列→+X，相邻 tile 重复边界顶点逐位相等（无裂缝不变量）。`WorldHost` 独立地形脏表与分段保存（仅脏地形 cell 重写 TERRAIN 段，其余段原字节保留），`OnSceneRebuilt` 保留未保存地形。
- **LOD 与后台重建**：`TerrainLod` + `framework/Terrain/TerrainSystem`；1 chunk = 2×2 tile（组号 `floorDiv(cell,2)` 支持负 cell），LOD0/1/2 stride 1/2/4 m → 网格 17/9/5；按组内 tile 到锚点 cell 的最小切比雪夫环选级（默认 lod0≤1、lod1≤3）；skirt 仅生成在相邻驻留 tile 目标 LOD 不同的边，LOD0 基础网格与 `MakeTerrainTileMeshData` 逐位一致；单 worker 后台构网 + 主线程每帧预算替换（`maxUploadsPerFrame=2`）+ 过期结果丢弃；`--lod0` 强制全 LOD0，`--lod-scene=corner|lod2` 验收场景。
- **编辑笔刷与撤销**：`editor/core/TerrainEdit` 射线拾取 + 覆盖/缺失 cell 判定 + stroke 状态机；笔刷按世界坐标写所有顶点落入半径的 tile（含边界邻 tile）并 pin 覆盖集，重复边界逐位相等；五笔刷（Raise/Lower/Smooth/Flatten/PaintLayer），提交进 UndoStack 并标地形脏 + 触发受影响 tile 重建，取消逐 cell 还原；覆盖不足时笔刷变灰并给出原因；`TerrainPanel` + 3D 视图笔刷环投影。
- **权重层与贴图**：`MeshVertex` 增 `u8vec4 weights`（32→36 B，location 3）、`MaterialDesc` 4 层单 pass 混合（layer0 + layer1..3，空槽白纹理，逐层 uvScale），GL/VK shader/管线同步；非层材质走原单纹理路径逐位不变。高度图导入（`editor/core/HeightmapImport`）固定读 16bit 灰度 PNG：256×256 输入双线性重采样到 257×257 采样点 → 16×16 tile（256 cell）；CLI `--import-heightmap` 等入口；演示资产 `assets/textures/terrain/`、`assets/worlds/terrain_layers/`（checker_a/b 两层）、`assets/worlds/heightmap_world/`。
- **物理碰撞**：M9 物理新增 `ShapeType3D::ConcaveMesh`（Jolt `MeshShapeSettings`，仅静态）；`BuildTerrainCollisionMesh(tile)` 导出 17×17=289 顶点 / 512 三角 / 1536 索引世界坐标网格，独立于渲染 LOD/skirt；Play 开始时 `TerrainSystem::SyncTerrainColliders()` 为驻留地形实体挂静态凹网格 collider（不污染 Play 快照），PlayStop 自动清除；播放期间流送冻结，播放中动态新 tile 碰撞留后续；`掉落立方体` 生成于原点地形高度 +5 m；SDK 公开头白名单新增 4 个地形头。
- **终态验证（2026-12-28）**：Debug/Release 构建 0 error / 0 warning（引擎 306 源、编辑器 43 源）；`--selftest=all` 四组 **World 196 / Terrain 471 / Stream 238 / WorldEdit 1097**，failures=0；Release `rendercheck.ps1` 默认与 `-Lod0` 各 **18/18** 通过；Release `worldwalk.ps1` GL 60 s（9900 帧 平均 6.06 ms 最大 14.37 ms 超 50 ms=0）、VK 20 s（3300 帧 平均 6.06 ms 最大 16.14 ms 超 50 ms=0），IO/挂载失败=0、0 ERROR/慢帧 WARN。
- **终态 rendercheck 基线（帧 64，1280×720）**：7 场景与 `demo_models` 世界同 M16.6 基线逐位不变；`world_demo` GL `059F2708967683AE` / VK `99E1AFF2B7CD7EE9`（相对 M16.6 的 `4EDA085A63FCB21C` / `41A1F96FA57D53C4` 变化来自 M17.4 地形层材质路径与用户验收编辑 `world_demo` cell，2026-12-28 21:35:53；`-Lod0` 结果相同）。过程截图 SHA-256 已记录于 `log/新增地形编辑器.md` §7.4 并清理。R2 验收修复后（2026-12-30）`world_demo` 基线为 GL `969B4C1AD2D68C5E` / VK `C59F82527BF260B1`（`-Lod0` 同哈希），其余 7 场景与 `demo_models` 逐位不变。
- **R2 验收修复（2026-12-30，详见 `log/地形组件改进.md`）**：修复删除地形后 chunk 仍渲染（`RemoveTerrain` + 销毁队列 flush）；编辑器 3D 场景相机可调（FOV/近裁剪/远裁剪/轨道最远距离，`editor.settings.json` → `sceneCamera`）以完整展示 16×16 tile 大地形；地形接缝（`TerrainEdgeHeights` 按 LOD 存邻居越界内点使法线跨 tile 连续 + 地形层贴图改 `LoadTiledTexture`：Linear/Repeat/Mipmap）；背面黑线（`mesh.frag` 双面片元 `gl_FrontFacing` 翻转法线，GL/VK SPIR-V 同步）；撤销卡顿（`Command::NeedsSceneRebuild` 仅结构命令整场重建，笔刷撤销按 uid 懒恢复资产）；多地形笔刷（`Raycast` 记录命中 `terrainEntity`、`GatherBrushCellsFor/WriteTile` 按实体路由、修正带 `gridOffset` 落点）；空闲更新快（组件指纹签名 + 缓存 bounds/材质代数 + 空闲快路径 + `GLShader::Location` 透明查找免字符串分配）。`--selftest=r2` 204 → 300（新增边界法线、删除清理、多地形成/撤销/重载、场景相机与重建标志、空闲快路径 5 组）。 R2 第二轮验收修复（同日）：背面裙边高光亮条（裙边底顶点法线改继承上边缘表面法线，双面光照下背面明暗一致）；检视面板 `Terrain` 组件注册绘制器并支持中途修改 `tileMin/tileMax`（系统即时扩容 `EnsureRange`/清理范围外瓦片），`--selftest=r2` 300 → 321。 R2 第三轮验收修复（同日）：背面亮黄虚线根因为相邻 tile 双裙边共面 z-fighting 且正面一侧不翻转、朝上法线吃满直射光——裙边法线改取上边缘法线反向 + 绕序改朝内（从下看与底面同暗、从上看与顶面同亮），平地亦复现的虚线随之消除。 R2 第四轮验收修复（同日）：第三轮仅消除着色表现，几何重叠仍在（相邻 tile 级差边界双方都生成裙边、共面重叠），过绘制视图可见重叠亮线且随视角 LOD 重排变化——裙边生成条件由「邻居 level 不同」改为「仅较粗一方（self.level > neighbor.level）」生成，消除共面重叠，overdraw 与背面 z-fighting 一并根除（`WorldEditSelfTest` 顶点/索引/重建计数断言同步：corner 锚点 totalVertices 2232→2164）。 R2 代码审查收尾（同日）：去重（材质同步提取 `framework/Terrain/TerrainMaterialSync.h`、碰撞同步与 legacy states 同步各自收口）、清理死代码、范围上限统一为单轴 64 tile（`kTerrainMaxTilesPerAxis`，`Create` 失败回滚删 `terrain.json`）、编辑态 chunk 销毁即时 flush；`--selftest=r2` 321 → 326，构建/自测/rendercheck/worldwalk 全绿且哈希逐位不变（详见 `log/地形组件改进.md`）。

---

## 稳定性与验证

> 以下为历史验收记录（当时使用 `GSEngineShell` 作为运行宿主；该宿主已于 2026-12-20 移出解决方案，记录在案不代表当前仍可直接复跑）。

- Debug 构建下 Vulkan 后端会自动启用 `VK_LAYER_KHRONOS_validation`（找不到校验层时照常运行），
  校验消息以 `[VK validation]` 前缀进日志；Windows 上若校验层不在默认搜索路径，可设 `VK_ADD_LAYER_PATH` 指向 Vulkan SDK 的 `Bin`。
- GL 与 VK 两路的画面已逐像素对比一致，`Renderer2DStats`（drawCalls / quadCount / textureBinds）同场景数字一致。
- 稳定性回归覆盖：长时间运行、反复窗口 resize（含小于虚拟分辨率的小窗口与最小化恢复）、
  控制台 F1 开关、纹理热重载（同尺寸原地更新与尺寸变化重建）、超单批自动冲批；全程零校验错误、退出路径干净。
- 3D 验收（M7）：确定性 3D 探针（固定相机/几何/变换 + 3D 上叠加 2D 面板与文字）GL 与 VK 1280×720 逐像素对比
  921600 像素中仅 56 个像素相差 1 LSB（最大差值 1），`Renderer3DStats` 两后端相同（`drawCalls=5 triangles=50`）；
  乱序提交（地面最后画）验证深度测试近盖远正确；`--scene=3d` 下 resize / 最小化恢复 / F1 / 网格重建 / 纹理热重载
  与 5 分钟 Debug + 校验层长跑均 0 校验消息 / 0 ERROR / 0 WARN，退出干净。
- 3D 验收（M10/M11）：确定性探针（固定机位、13 次交错 `DrawMesh`：OBJ ×3 / GLB ×2 / 图元与地面）在
  GL / VK × 合批开 / 关四组下 `Renderer3DStats` 完全一致（合批开 `drawCalls=5 instancedDraws=4 instancesDrawn=13 savedDraws=8`，
  合批关 `drawCalls=13`；`triangles=146` 两组一致）；同后端合批开/关逐像素 0 差异（921600 像素），
  GL↔VK 仅 2 个像素的三角边缘差异（合批开/关均存在，属既有光栅化差异）。OBJ 与 GLB 解析出相同的 24 顶点 / 36 索引 / UV / 法线，
  验证 OBJ 的 v 翻转与 glTF 约定对齐；`assets/scenes/demo_models.scene` 在编辑器 OpenGL 下加载 7 实体、属性面板显示"模型"路径与"运行时模型: 已绑定"。
  Vulkan + 校验层 5 分钟长跑 `0 ERROR / 0 WARN / 0 validation`，退出干净。
- 光照渲染验收（M15，2026-12-27）：M15.0–M15.6 每阶段均经 无头探针（纯 CPU 断言）+ 编辑器 `--api=opengl|vulkan` 实机走查 + `PrintWindow` 截图哈希归档；M15.6 最终走查 8 次运行（GL/VK × 地形靶 `demo_lighting.scene` 六档调试视图与 `prof render`、旧场景 `demo_post.scene` 后处理回归、`demo.scene` 2D 冒烟、`debugView` 持久化与重启恢复）全部 exit=0、0 ERROR / 0 WARN / 0 VUID。`demo_lighting.scene` 在 GL 与 VK 下逐 pass GPU 计时均有效（本机 Debug 约 阴影 0.76 ms / 场景 0.15 ms / 后处理 0.00 ms），绘制计数一致（`draw=7 三角=522494 合批前提交=22 实例化=4 批/22 实例 省=15 选光拆分=3 阴影 draw=105 三角=2612410`），VK 管线缓存条目 6；六档调试视图在双后端逐档可切、不崩。2026-12-27 验收后按用户需求修订 UI 入口：顶栏新增「设置 → 渲染设置」独立浮窗（`RenderSettingsPanel`，整合原场景视图的阴影/后处理/调试视图设置行与原底部「渲染调试」面板，可拖出停靠区），GL/VK 各 2 次走查（首次 + 重启恢复）均 exit=0、0 ERROR / 0 WARN / 0 VUID，截图 `log/shots_m15/m15_6_fix_*`（14 张，哈希见日志 §8.8.4）。2026-12-27 用户反馈阴影痤疮：诊断为**设置问题**（三项 bias 全被拉到 0，叠加级联 149.1 m / λ 0.22 放大），阴影生成逻辑无误（默认参数对照画面干净，仅恢复 bias 或仅恢复级联均可消除）；渲染设置阴影段新增「恢复默认」按钮与三项 bias 全 0 橙色警告，GL/VK 各 1 次走查 exit=0、0 ERROR / 0 WARN / 0 VUID，截图 `log/shots_m15/m15_6_fix2_*`（8 张，哈希见日志 §8.9.4）。2026-12-27 收尾审查（框架分层 / 冗余 / 实现 / GL-VK 同步）：把场景光照收集协议由 `framework/SceneLightVisitor.h` 迁至 `foundation/Lighting/LightCollector.h`（消除 foundation 反向依赖 framework），并修正 `_uid` 还原边界、VK 注释与格式等，详见 `log/光照渲染系统.md` §10；过程截图属临时测试产物已清理、不入库（SHA-256 记录保留在日志中）。逐阶段记录、缺陷修复与实机验收步骤见 `log/光照渲染系统.md`。
- 地形系统验收（M17，2026-12-28）：Debug/Release 构建 0 error / 0 warning（引擎 306 源、编辑器 43 源）；`--selftest=all` 四组 World 196 / Terrain 471 / Stream 238 / WorldEdit 1097，failures=0；Release `rendercheck.ps1` 默认与 `-Lod0` 各 18/18 通过，7 场景与 `demo_models` 世界逐位不变，`world_demo` 终态 GL=`059F2708967683AE` / VK=`99E1AFF2B7CD7EE9`；Release `worldwalk.ps1` GL 60 s（9900 帧 平均 6.06 ms 最大 14.37 ms 超 50 ms=0）、VK 20 s（3300 帧 平均 6.06 ms 最大 16.14 ms 超 50 ms=0），IO/挂载失败=0；过程截图 SHA-256 记录后清理，详见 `log/新增地形编辑器.md`。
- 方案、里程碑与每轮实施记录见 `log/添加Vulkan图形库支持.md`（双后端/合批/模型）、`log/光照渲染系统.md`（M15 光照渲染）、`log/地形世界分块和流送处理.md`（M16 世界分块与流送）、`log/新增地形编辑器.md`（M17 地形系统）。

---

## 出处

从 `D:/EngineProject/EVAEngine` 提取，基线 tag `m7.0-loop`（2026-12-11）。
提取时的取舍全部记录在上面的边界表里；母工程继续演进游戏部分，本工程独立演进引擎部分。
