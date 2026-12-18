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
| `render/` | Device / Texture / Shader / Buffer / FBO / Camera2D / 合批渲染器 / Camera3D / Renderer3D / Mesh | `SpriteBatch.cpp` `Mesh.cpp` `backend/gl/GLRenderer2D.cpp` `backend/gl/GLRenderer3D.cpp` `backend/vk/VKBackend.cpp` `backend/vk/VKRenderer3D.cpp` |
| `assets/` | 资源根寻址、图片解码、BMFont、图集 | `AssetPaths.h` `TextureAtlas.h` |
| `foundation/` | 资源管理、文本排版、音频系统、输入映射、控制台、调试绘制 | `TextRenderer.cpp` `AudioSystem.h` |
| `app/` | `Application`（组合根）、`Layer` / `LayerStack`、`EngineContext` | `Application.h` |
| `framework/` | 场景与实体、动画、瓦片地图、网格移动、数据表、存档设施、UI 组件 | `Scene.h` `Tilemap.h` `UIElement.h` |

| 留在游戏侧（**没有搬**） | 为什么 |
|---|---|
| `framework/battle/`（回合制状态机、伤害公式、BattleUnit） | 「速度决定先手」「atk − def/2」是玩法规则，换一个游戏就不成立。后续用脚本重建 |
| `framework/event/`（JSON 事件脚本解释器及其指令集） | 不同游戏有不同的事件模型；它属于内容层，不属于引擎 |
| `framework/ui/` 里 6 个游戏菜单（主菜单/道具/状态/存档/装备/法术） | 菜单的条目就是玩法定义；引擎只提供 `UIElement / UIPanel / UILabel / UIList / UIBar / UIDialogue / UIManager / UITheme` 这些零件 |
| `src/game/**` 全部 | 游戏逻辑与内容（`FieldLayer`、`GameState`、`GameDatabase`、`PartyJoin`、`EquipItem`、`FieldSpell`、`LevelUp`…） |
| `tests/**` | 引擎抽取是一次性的结构动作；行为由原工程 `EVAEngine` 的 686 个用例继续守着（tag `m7.0-loop`） |
| 游戏资源（地图 / 音频 / 角色贴图 / 数据表） | 引擎只带最小自检资源，见下 |

---

## 目录

```
GSEngine/
├── GSEngine.slnx            解决方案（VS 2022 17.10+ 的新格式，两个工程）
├── GSEngine.vcxproj         ① 静态库工程（Debug/Release · x64）
├── GSEngineShell.vcxproj    ② 宿主 exe（按 F5 能跑起来的那一个）
├── src/
│   ├── core/  platform/  render/  assets/  foundation/  app/
│   └── framework/           场景、瓦片、UI 组件、数据表、存档设施
├── shell/                   宿主层：main.cpp + EngineShellLayer（2D 自检）+ Scene3DLayer（--scene=3d 的 3D 示例 + 2D HUD）
├── assets/                  引擎运行时需要的最小资源
│   ├── shaders/gl/sprite.vert|frag   OpenGL 副本（GLSL 330）；Renderer2DFactory / ConsoleLayer 经 ShaderLibrary 读它
│   ├── shaders/gl/mesh.vert|frag     3D 网格着色器 OpenGL 副本（GLSL 330）
│   ├── shaders/vk/sprite.vert|frag   Vulkan 副本（GLSL 450，诊断用）；*.spv 为预编译 SPIR-V（提交进仓库）
│   ├── shaders/vk/mesh.vert|frag     3D 网格着色器 Vulkan 副本（GLSL 450）+ mesh.vert.spv / mesh.frag.spv
│   ├── textures/ui_atlas.png        UITheme 的九宫格图集
│   ├── fonts/yahei16.fnt|png        控制台与 UI 文本（含中文）
│   └── data/input.json              动作绑定表（改键不用重编译）
│       data/audio.json              音频登记表（默认是空的，游戏工程替换）
├── tools/compile_shaders.bat        用 Vulkan SDK 的 glslc 重编 assets/shaders/vk/*.spv（构建本身不依赖 SDK）
├── log/添加Vulkan图形库支持.md      双后端的方案、里程碑与每轮实施记录
└── third_party/             SDL3 / glad / glm / stb / nlohmann / Vulkan-Headers + volk + VMA / **imgui 1.93**（编辑器用，已编进库）
```

---

## 构建

用 VS 打开 `GSEngine.slnx`，选 `Debug|x64` 或 `Release|x64`：

| 工程 | 类型 | 产物 | 怎么用 |
|---|---|---|---|
| `GSEngine` | 静态库 | `x64/<Config>/GSEngine.lib` | 给下游游戏/编辑器链接，**不能直接运行** |
| `GSEngineShell` | 控制台 exe | `x64/<Config>/GSEngineShell.exe` | 按 F5 直接跑；生成后自动把 `SDL3.dll` 拷到输出目录 |

> **`.lib` 按 F5 会报「不是有效的 Win32 应用程序」** —— 静态库是零件箱，不是车。
> 想验证引擎装好了没，把 `GSEngineShell` 设为启动项目再按 F5。

`GSEngineShell` 里的 `EngineShellLayer` 刻意做得极简：开窗 → 深色清屏 → 用引擎自己的字体画三行字
→ 叠上调试 HUD（F2 开关）。它串起窗口、渲染器、字体排版、资源缓存四条主干，坏一条屏幕上就少东西。
它不是 demo 也不是游戏；真正的游戏层落地后，这个文件可以整份删掉。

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
其它平台后端（本引擎图形后端是 `render/backend/gl` 与 `render/backend/vk`；imgui 编辑器尚未接入，届时再摘 `imgui_impl_vulkan`）。`LICENSE.txt` 保留在原处。

接入方式（一个 Layer 里就能跑）：

```cpp
ImGui_ImplSDL3_InitForOpenGL(window, glContext);
ImGui_ImplOpenGL3_Init("#version 330 core");
// 每帧：ImGui_ImplOpenGL3_NewFrame(); ImGui_ImplSDL3_NewFrame(); ImGui::NewFrame(); ... ImGui::Render();
```

> 注意：引擎主渲染走 320×240 虚拟分辨率 + 整数倍呈现；编辑器 UI 一般想按窗口实际像素画，
> 两者需要在 Presenter 之后单独一遍（或换一个不缩放的 FBO）。这一点等真正做编辑器时再定方案。

---

## 资源要求（少一样就少一块画面）

| 文件 | 缺了会怎样 |
|---|---|
| `assets/shaders/gl/sprite.vert` + `.frag`（OpenGL） | `Renderer2DFactory` 直接失败，画面全黑并打错误日志 |
| `assets/shaders/vk/sprite.vert.spv` + `.frag.spv`（Vulkan） | 同上（Vulkan 后端只吃 SPIR-V；`tools/compile_shaders.bat` 重新生成） |
| `assets/shaders/gl/mesh.vert` + `.frag`（OpenGL） | `CreateMeshRenderer()` 失败返回 nullptr，3D 画面不可用（2D 不受影响） |
| `assets/shaders/vk/mesh.vert.spv` + `.frag.spv`（Vulkan） | 同上（`tools/compile_shaders.bat` 重新生成） |
| `assets/textures/ui_atlas.png` | UI 面板/光标/九宫格画不出来 |
| `assets/fonts/yahei16.fnt` + `.png` | 控制台与 UI 文本一个字都没有（`pixel8` 只有 ASCII，不能画中文） |
| `assets/data/input.json` | 按键映射为空，所有 `InputAction` 都读不到 |
| `assets/data/audio.json` | 只影响"按名字播放"；可以完全不提供，改用路径直接播 |

> 字体说明：`yahei16` 是从系统字体烘焙出的**位图产物**，仓库里不含 TTF。
> 若要公开发布，请换成 OFL/CC0 授权的字体重新烘焙（母工程的 `tools/fonts/FontBaker` 可以做这件事）。

---

## 两条约定（继承自母工程，别推翻）

1. **SDL 只出现在 `platform/backend/`，glad 只出现在 `render/backend/gl/`，Vulkan 只出现在 `render/backend/vk/`。** 其它层拿到的是接口
   （`IWindow` / `IInput` / `IDevice` / `IShader` / `ITexture` / `IRenderer2D` / `IRenderer3D`），换后端不用动上层。
2. **`render/` 层不读文件。** 着色器源码由调用方传入——这样渲染器能脱离磁盘单测。
   跨后端着色器由 `assets/ShaderLibrary` 按当前激活后端读取（GL → `shaders/gl/`，VK → `shaders/vk/*.spv`）。

图形后端的切换是**启动期**行为：`AppConfig.api` 默认 `Auto`（优先 Vulkan，初始化失败回退 OpenGL），
宿主可用命令行 `--api=auto|vulkan|opengl` 覆盖；不支持运行中热切。

命名空间是 `gs`（2026-12-18 由历史命名 `eva` 整体替换）。宿主工程与引擎共用同一个命名空间，
这样下游写 `gs::Application` 时不用再切上下文。

---

## 3D 渲染

3D 与 2D 是两套**互相独立**的接口与实现，但共享同一套基础设施（着色器双轨库、纹理、缓冲、离屏 FBO、Presenter、后端切换）。
上层只依赖 `src/render/` 的公共抽象，不感知当前是 OpenGL 还是 Vulkan：

- 接口：`Camera3D`（透视相机，GL 约定，Vulkan 的坐标修正集中在 `VKRenderer3D` 一处）、`IRenderer3D`（`BeginScene / DrawMesh / EndScene / Stats / IsValid`）、
  `Mesh`（顶点 `position + normal + uv` 32 字节，程序化 `MakeBoxMeshData` / `MakePlaneMeshData`）、`CreateRenderer3D(source)` 公共工厂，
  以及 `src/foundation/Renderer3DFactory.h` 的 `CreateMeshRenderer()`（自动加载 `mesh` 着色器）。
- MVP 能力：深度测试（`FramebufferDesc::depth = true` + `IFramebuffer::ClearDepth()`）、单方向光 Lambert（环境光 0.28 + 漫反射 0.72，顶点法线）、
  贴图 × 颜色 tint；两个后端（`GLRenderer3D` / `VKRenderer3D`）行为一致。暂不含模型加载器、PBR、骨骼、阴影。
- 3D 需要带深度的离屏目标：`AppConfig{ .virtualWidth = 1280, .virtualHeight = 720, .depthBuffer = true }`；
  同一个 FBO 里先 3D 后 2D（HUD/文字）时，2D 管线不参与深度测试，状态互不污染。
- 示例：`GSEngineShell.exe --scene=3d`（默认 `--scene=2d` 是 M6 的 2D 基线）；`Scene3DLayer` 旋转立方体 + 棋盘格地面 + 漂浮块 + 2D HUD，
  可与 `--api=vulkan` / `--api=opengl` / `--api=auto` 任意组合。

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

## 稳定性与验证

- Debug 构建下 Vulkan 后端会自动启用 `VK_LAYER_KHRONOS_validation`（找不到校验层时照常运行），
  校验消息以 `[VK validation]` 前缀进日志；Windows 上若校验层不在默认搜索路径，可设 `VK_ADD_LAYER_PATH` 指向 Vulkan SDK 的 `Bin`。
- GL 与 VK 两路的画面已逐像素对比一致，`Renderer2DStats`（drawCalls / quadCount / textureBinds）同场景数字一致。
- 稳定性回归覆盖：长时间运行、反复窗口 resize（含小于虚拟分辨率的小窗口与最小化恢复）、
  控制台 F1 开关、纹理热重载（同尺寸原地更新与尺寸变化重建）、超单批自动冲批；全程零校验错误、退出路径干净。
- 3D 验收（M7）：确定性 3D 探针（固定相机/几何/变换 + 3D 上叠加 2D 面板与文字）GL 与 VK 1280×720 逐像素对比
  921600 像素中仅 56 个像素相差 1 LSB（最大差值 1），`Renderer3DStats` 两后端相同（`drawCalls=5 triangles=50`）；
  乱序提交（地面最后画）验证深度测试近盖远正确；`--scene=3d` 下 resize / 最小化恢复 / F1 / 网格重建 / 纹理热重载
  与 5 分钟 Debug + 校验层长跑均 0 校验消息 / 0 ERROR / 0 WARN，退出干净。
- 方案、里程碑与每轮实施记录见 `log/添加Vulkan图形库支持.md`。

---

## 出处

从 `D:/EngineProject/EVAEngine` 提取，基线 tag `m7.0-loop`（2026-12-11）。
提取时的取舍全部记录在上面的边界表里；母工程继续演进游戏部分，本工程独立演进引擎部分。
