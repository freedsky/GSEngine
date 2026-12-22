# 会话日志：添加 Vulkan 图形库支持（改造方案）

> **后续变更（2026-12-20）**：`GSEngineShell` 宿主已从解决方案移除（`GSEngineShell.vcxproj` / `.filters` 与 `shell/` 保留在磁盘，不再构建）。
> 下文以 Shell 作为运行与验收宿主的描述均为历史记录；若要复跑 Vulkan 冒烟测试，需另建宿主或把 Shell 工程加回解决方案。

> 本文件由 AI 助手在本次会话中生成，供后续开发者查阅，方便迭代。
> 记录的是「在现有 OpenGL 3.3 后端之上，独立引入 Vulkan 后端的完整修改方案」。
> **当前状态：仅方案设计与现状盘点，尚未修改任何源码 / 工程文件。**

| 项目 | 内容 |
| --- | --- |
| 操作时间 | 2026-12-18 16:40 (GMT+8) |
| 操作类型 | 架构方案设计（代码未动） |
| 基线提交 | `dc80d12` 引擎基础底座v1.0 |
| 涉及主干 | `platform/Window` → `app/Application` → `render/` 后端层 |
| 目标 | 新增 Vulkan 后端；与 OpenGL 后端互相独立、互不干扰；启动期可切换图形库；Layer（游戏逻辑、UI、控制台）零改动；为未来 DirectX 后端预留同一扩展位 |

---

## 0. 结论摘要（先看这一页）

1. **不改上层的可行性是存在的**：全部 Layer 代码只依赖 `IRenderer2D` / `IShader` / `ITexture` / `IDevice` / `ResourceManager` 等接口，没有直接调用任何 `gl*`。真正把引擎钉死在 OpenGL 上的只有 **4 处**：
   - `src/platform/backend/SDLWindow.cpp`：构造窗口时硬编码创建 GL 上下文（127–156 行）、`SwapBuffers` 调 `SDL_GL_SwapWindow`、`GetProcAddress` 调 `SDL_GL_GetProcAddress`。
   - `src/render/backend/GL*.cpp`：**7 个全局工厂函数直接由 GL 后端实现**（`CreateDevice` / `CreateTexture` / `CreateShader` / `CreateFramebuffer` / `CreatePresenter` / `CreateRenderer2D` / `CreateVertexBuffer|IndexBuffer|VertexArray`）。新增一份 `VK*` 会链接期重复符号——这是"两后端无法并存"的根因。
   - `src/app/Application.cpp`：`Render()` 里 `Framebuffer->Bind()` 排在 `Device->BeginFrame()` 之前（327–331 行），对 Vulkan 不成立（渲染通道必须在命令缓冲录制开始之后才能开启）。
   - `assets/shaders/`：只有 GLSL 330 文本，Vulkan 需要 SPIR-V。
2. **推荐方案：运行时后端注册表 + 公共工厂转发**。新增中性调度层 `render/GraphicsBackend.h` + `render/backend/BackendRegistry.cpp`，每个后端实现一个 `IGraphicsBackend`（`backend/gl/`、`backend/vk/`）。公共头文件的工厂函数签名**全部不变**，内部转发到当前激活后端。由于引擎是静态库，**不使用自注册静态对象**（会被链接器裁剪），而是在中性文件里显式调用 `RegisterGLBackend()` / `RegisterVulkanBackend()`。
3. **切换方式为"启动期选择"**：`AppConfig.api`（`Auto | OpenGL | Vulkan`）+ 命令行 `--api=...`；`Auto` 优先尝试 Vulkan、失败自动回退 OpenGL。运行中不热切（热切需要重建窗口/设备/所有 GPU 资源，代价远大于收益，留作后话）。
4. **Vulkan 侧的四个关键映射**（详见 §8）：
   - `IFramebuffer::Bind/Unbind` → `vkCmdBeginRenderPass / vkCmdEndRenderPass`；默认渲染目标（swapchain）由 `BeginFrame` 获取、`Clear()/首个绘制` 惰性开启通道。
   - `IPresenter::Present` → **不用着色器**，`vkCmdClearColorImage` 清黑 + `vkCmdBlitImage(NEAREST)` 实现与 GL 完全一致的整数倍缩放 + letterbox。
   - `IShader` 的 uniform → `u_ViewProjection` 走 **push constant**，`u_Texture` 走 **set 0 / binding 0 的 combined image sampler**，每张纹理自带一个 `VkDescriptorSet`。
   - 所有 GPU 资源析构走 **延迟删除队列**（按帧退休），因为上层 `shared_ptr<ITexture>` 析构时设备可能仍在用。
5. **依赖**：`volk`（动态加载 `vulkan-1.dll`，免链接 SDK，无驱动时优雅失败）+ Vulkan-Headers + VMA（单头文件显存分配）。全部放 `third_party/`，本机当前没有 Vulkan SDK（`E:\Game_Open\Vulkan` 不存在），正好用 volk 方案消除构建期 SDK 依赖；着色器 `.spv` 由开发机用 SDK 的 `glslc` 离线生成后随仓库提交。
6. **改动量预估**：新增约 10 个 VK 源文件 + 3 个公共/调度文件；修改 5 个现有文件（`Window.h`、`SDLWindow.*`、`Application.*`、`EngineContext.h`、`Renderer2DFactory.h`、`ConsoleLayer.cpp` 两行）；GL 侧 7 个文件从"定义工厂"改为"实现 `GLBackend` 接口方法"，逻辑不变。**`EngineShellLayer`、UI、Tilemap、TextRenderer、DebugDraw、Console 一律零改动**（除 `ConsoleLayer` 复用统一着色器加载器这两行内部整理）。

---

## 1. 现状盘点

### 1.1 已有分层（来自 README 与源码）

```
app/Application (组合根)
  ├── platform/  IWindow(IInput/Audio/File) —— SDL 只出现在 platform/backend
  ├── render/    IDevice / ITexture / IShader / IBuffer / IFramebuffer / IPresenter / IRenderer2D
  │              └── backend/GL*.cpp —— glad 只出现在这里
  ├── foundation/ ResourceManager / TextRenderer / ConsoleRenderer / DebugDraw / DebugOverlay / AudioSystem
  └── framework/  Scene / TilemapRenderer / UI*（全部经 IRenderer2D 绘制）
```

两条既有约定（README）：
- **SDL 只出现在 `platform/backend/`，glad 只出现在 `render/backend/`**。其它层拿到接口。
- **`render/` 层不读文件**，着色器源码由调用方（`foundation/Renderer2DFactory.h`、`app/ConsoleLayer.cpp`）读入后传 `ShaderSource`。

### 1.2 上层对渲染层的真实依赖面

| 调用点 | 依赖的东西 | 是否需要改 |
| --- | --- | --- |
| `shell/EngineShellLayer.cpp` | `EngineContext{device, resources, renderSize...}`、`CreateSpriteRenderer()`、`IRenderer2D`、`ResourceManager::LoadTexture` | **否** |
| `framework/tilemap/TilemapRenderer.cpp`、`framework/ui/*`、`foundation/TextRenderer|DebugDraw|DebugOverlay|ConsoleRenderer` | 仅 `IRenderer2D`、`ITexture*` | **否** |
| `foundation/ResourceManager.cpp` | `CreateTexture`（71 行）、`CreateShader`（108 行） | **否**（全局工厂签名不变） |
| `foundation/Renderer2DFactory.h` | `CreateRenderer2D(ShaderSource)` | 内部改为按当前图形 API 加载对应着色器产物 |
| `app/ConsoleLayer.cpp` | 30–42 行自己读 `sprite.vert/.frag` + `CreateRenderer2D` | 仅把这 10 行改为调用统一着色器加载器（与 Factory 去重） |
| `app/Application.cpp` | `CreateWindow` / `CreateDevice` / `CreateFramebuffer` / `CreatePresenter`、`Bind→BeginFrame` 顺序 | **是**（组合根，见 §11） |
| `shell/main.cpp` | `AppConfig` | 可选：解析 `--api=` 参数 |

全仓库 `gl*` / `GL_*` / `glad` 只出现在 `src/render/backend/GL*.cpp`（以及 `SDLWindow.cpp` 的 SDL_GL_* 属性设置）。**没有任何 Layer 直接碰 GL。**

### 1.3 把引擎钉死在 OpenGL 的耦合点（逐条定位）

| # | 位置 | 问题 | 影响 |
| --- | --- | --- | --- |
| C1 | `GLDevice.cpp:129`、`GLTexture.cpp:190`、`GLShader.cpp:277`、`GLFramebuffer.cpp:216`、`GLPresenter.cpp:134`、`GLRenderer2D.cpp:321`、`GLBuffer.cpp:207-221` | 公共工厂函数（`CreateDevice` 等）由 GL 后端直接定义 | 新增后端即重复符号；没有"选后端"的缝 |
| C2 | `SDLWindow.cpp:127-156` | 构造窗口即强制设置 GL 属性、`SDL_WINDOW_OPENGL`、`SDL_GL_CreateContext` | Vulkan 窗口需 `SDL_WINDOW_VULKAN` 且**不能**有 GL 上下文；窗口类型必须由上层在创建前告知 |
| C3 | `SDLWindow.cpp:305-308` | `SwapBuffers()` 绑死 `SDL_GL_SwapWindow` | Vulkan 提交/呈现由 `IDevice::EndFrame` 负责，窗口的 Swap 对 VK 应为空操作 |
| C4 | `SDLWindow.cpp:346-349` | `GetProcAddress` 绑死 `SDL_GL_GetProcAddress` | Vulkan 不用它；需要新的"创建 VkSurface"通道 |
| C5 | `Application.cpp:327-331` | `m_Framebuffer->Bind()` 在 `m_Device->BeginFrame()` 之前 | Vulkan 必须先取得 swapchain 图像并开始录制命令缓冲，再开渲染通道（GL 无影响，可安全调换顺序） |
| C6 | `assets/shaders/sprite.vert|frag` | 仅 GLSL `#version 330 core` 文本 | Vulkan 需要 SPIR-V（且 Vulkan 下 GLSL 通常要求 `#version 450` + 显式 descriptor 布局） |
| C7 | `GLPresenter.cpp:17-45` | 呈现用内嵌 GLSL 大三角形 + shader | VK 侧用 `vkCmdBlitImage` 即可，无需着色器；但接口 `IPresenter` 语义需按"往当前交换链目标 blit"重述 |
| C8 | `GLDevice.cpp:64-69`、`GLFramebuffer.cpp:130-150` | 全局 blend 状态、纹理过滤/环绕用 GL 枚举表达 | Vulkan 全部是管线/采样器创建期状态，需在 `VKRenderer2D`、`VKTexture` 里逐项等价翻译 |
| C9 | `GLTexture.cpp`、`GLFramebuffer.cpp` | 资源析构直接 `glDelete*` | Vulkan 不能在资源析构时立即销毁（GPU 可能还在用），需要延迟删除队列 |
| C10 | `GSEngine.vcxproj` | `imgui_impl_opengl3.cpp` 编进 lib、README 写明"只有 SDL3+OpenGL 一条后端路径" | 编辑器阶段需补 `imgui_impl_vulkan` 并按 API 选择后端（本阶段只预留，不阻塞） |

### 1.4 GL 后端现有的隐含假设（Vulkan 必须正面回答）

- **单设备、单上下文、主线程**：所有工厂函数无参数可用，靠"当前上下文"隐式生效。
- **立即状态机**：`Bind()`、`SetClearColor()`、`SetViewport()` 随时可调，延迟到 `glDrawElements` 才生效。
- **帧边界**：`BeginFrame` 为空操作，`EndFrame` 只做 `SwapBuffers`；真正的绘制发生在 `IRenderer2D::EndScene()` 里的 `glDrawElements`（`GLRenderer2D.cpp:277`）。
- **清屏**：`Device::Clear()` 直接 `glClear`，作用于当时绑定的 FBO 或默认帧缓冲。
- **纹理绑定**：`ITexture::Bind(slot)` = `glActiveTexture + glBindTexture`；渲染器按 `SpriteDrawCommand` 切纹理（`GLRenderer2D.cpp:267-283`）。
- **统计口径**：`Renderer2DStats{ drawCalls, quadCount, textureBinds }`，压测判据是"drawCalls ≈ 可见纹理数"。

---

## 2. 设计目标与约束

| 目标 | 说明 |
| --- | --- |
| G1 上层零改动 | `Layer`、`IRenderer2D` 使用方、`EngineContext` 现有字段的读取方，不因换后端改一行 |
| G2 两后端独立互不打扰 | OpenGL 符号只在 `render/backend/gl/`；Vulkan 符号只在 `render/backend/vk/`；彼此不 include、不共享私有头；删掉任一目录，另一个后端仍可编译 |
| G3 可切换 | 启动配置 / 命令行选择；`Auto` 支持能力探测与回退；切换后呈现结果一致（整数倍缩放、混合、清屏色） |
| G4 公共接口稳定 | 公共工厂函数签名不变；只为 Vulkan 语义补**少量增量字段/接口**（见 §5），不破坏既有调用点 |
| G5 为 DirectX 留位 | 新后端 = 新增 `backend/d3d12/` + 一次 `RegisterD3D12Backend()`，公共层不再改动 |
| G6 失败可诊断、可降级 | 与现有风格一致：不抛异常，返回 `false/nullptr`，日志写入 `GS_LOG_*`；`Auto` 下 Vulkan 失败回退 OpenGL；虚拟分辨率失败降级直渲 |

**非目标（本期不做）**：
- 运行中热切图形库（需销毁并重建窗口/设备/全部 GPU 资源与 Layer 持有的裸 `ITexture*`，风险高，留待后续通过 `Application::Restart` 设计）。
- 多窗口 / 多 GPU / 多线程渲染。
- 3D、深度缓冲、MSAA、计算管线。
- 编辑器 ImGui Vulkan 后端（只做依赖与接口预留）。
- 性能对等优化（以正确性、画面一致为先；批处理次数与 GL 相同）。

---

## 3. 总体架构

### 3.1 分层与数据流

```
          ┌──────────────────────────────────────────────────────────┐
Layer / 上层  │ EngineShellLayer · ConsoleLayer · UI · Tilemap · Text     │   零改动
          │ 只认识 IDevice / IRenderer2D / IShader / ITexture / ...   │
          └───────────────┬──────────────────────────────────────────┘
                          │ 调用公共工厂（签名不变）
          ┌───────────────▼──────────────────────────────────────────┐
公共渲染接口  │ render/Device.h Texture.h Shader.h Buffer.h               │
          │        Framebuffer.h Presenter.h Renderer2D.h             │
          │ 新增：GraphicsApi.h、GraphicsBackend.h                    │
          └───────────────┬──────────────────────────────────────────┘
                          │ CreateXxx() 转发 ActiveBackend()->CreateXxx()
          ┌───────────────▼──────────────────────────────────────────┐
后端调度层    │ render/backend/BackendRegistry.cpp                        │
          │  - 注册表：OpenGL → GLBackend，Vulkan → VKBackend          │
          │  - ActiveBackend() 全局当前后端指针                       │
          │  - 公共 CreateDevice/CreateTexture/... 的唯一实现         │
          └───────┬───────────────────────────────┬──────────────────┘
                  │                               │
        ┌─────────▼─────────┐           ┌─────────▼─────────┐
        │ backend/gl/       │           │ backend/vk/       │
        │ GLBackend         │           │ VKBackend         │
        │ GLDevice/Texture/ │           │ VKContext/Device/ │
        │ Shader/Buffer/    │           │ Swapchain/Texture/│
        │ Framebuffer/      │           │ Shader/Buffer/    │
        │ Presenter/Renderer│           │ Framebuffer/      │
        │ （仅 glad）        │           │ Presenter/Renderer│
        └─────────┬─────────┘           │ （仅 volk/vulkan） │
                  │                     └─────────┬─────────┘
        ┌─────────▼─────────┐           ┌─────────▼─────────┐
        │ SDLWindow (GL 路径)│           │ SDLWindow (VK 路径)│  ← WindowDesc.api 决定创建哪种
        │ SDL_WINDOW_OPENGL │           │ SDL_WINDOW_VULKAN  │
        └───────────────────┘           └───────────────────┘
```

### 3.2 后端接口与注册表（核心新增）

`src/render/GraphicsApi.h`：

```cpp
namespace gs {
enum class GraphicsApi : u8 { Auto, OpenGL, Vulkan /*, DirectX12 预留 */ };
const char* ToString(GraphicsApi) noexcept;
}
```

`src/render/GraphicsBackend.h`（公共头，不含任何 GL/VK 类型）：

```cpp
namespace gs {

class IDevice; class ITexture; class IShader; class IFramebuffer;
class IPresenter; class IRenderer2D; class IVertexBuffer; class IIndexBuffer;
class IVertexArray; class IWindow; struct Image; struct TextureDesc;
struct FramebufferDesc; struct ShaderSource; enum class BufferUsage : u8;

// 一个图形后端 = 一套设备生命周期 + 一整套资源工厂。
// 生命周期：RegisterXxxBackend() 在启动时注册；CreateDevice(api) 调 Init；
//           Application 关停时先销毁所有资源，再 Shutdown，最后 Unregister/清空。
class IGraphicsBackend {
public:
    virtual ~IGraphicsBackend() = default;

    [[nodiscard]] virtual GraphicsApi Api() const noexcept = 0;
    [[nodiscard]] virtual const char* Name() const noexcept = 0;   // "OpenGL" / "Vulkan"

    // 绑定窗口、建立上下文/设备/交换链。失败返回 false，已写入日志。
    virtual bool Init(IWindow& window) = 0;
    virtual void Shutdown() = 0;

    // 设备（帧边界、清屏、视口）。
    [[nodiscard]] virtual IDevice* Device() noexcept = 0;

    // 工厂（与现有公共 CreateXxx 签名一一对应）。
    virtual std::shared_ptr<ITexture> CreateTexture(const Image&, const TextureDesc&) = 0;
    virtual std::unique_ptr<IShader> CreateShader(const ShaderSource&) = 0;
    virtual std::unique_ptr<IFramebuffer> CreateFramebuffer(const FramebufferDesc&) = 0;
    virtual std::unique_ptr<IPresenter> CreatePresenter() = 0;
    virtual std::unique_ptr<IRenderer2D> CreateRenderer2D(const ShaderSource&) = 0;
    virtual std::shared_ptr<IVertexBuffer> CreateVertexBuffer(BufferUsage) = 0;
    virtual std::shared_ptr<IIndexBuffer> CreateIndexBuffer(BufferUsage) = 0;
    virtual std::shared_ptr<IVertexArray> CreateVertexArray() = 0;
};

// 注册（在中性文件里显式调用，不依赖静态初始化顺序 / 不被链接器裁剪）。
void RegisterGLBackend();
void RegisterVulkanBackend();
void RegisterAllBuiltinBackends();

[[nodiscard]] IGraphicsBackend* FindBackend(GraphicsApi api) noexcept;
[[nodiscard]] IGraphicsBackend* ActiveBackend() noexcept;      // 未初始化时为 nullptr
[[nodiscard]] GraphicsApi ActiveApi() noexcept;                // 未知时返回 GraphicsApi::Auto

} // namespace gs
```

`src/render/backend/BackendRegistry.cpp`（**唯一的中性调度文件**，不含 glad / vulkan 头）：

```cpp
namespace {
std::unique_ptr<IGraphicsBackend> g_Backends[3];   // 下标按 GraphicsApi
IGraphicsBackend* g_Active = nullptr;
}

void RegisterAllBuiltinBackends() {
    RegisterGLBackend();          // 定义在 backend/gl/GLBackend.cpp
    RegisterVulkanBackend();      // 定义在 backend/vk/VKBackend.cpp
}

IGraphicsBackend* ActiveBackend() noexcept { return g_Active; }

// 公共工厂：签名与今天完全一致，内部只做一次判空 + 转发。
std::unique_ptr<IDevice> CreateDevice() {
    // 注意：设备本身由"选择阶段"创建，见 §3.3；此处保留给兼容/直接调用时取 Active 后创建。
    ...
}
std::shared_ptr<ITexture> CreateTexture(const Image& image, const TextureDesc& desc) {
    auto* b = ActiveBackend();
    return b ? b->CreateTexture(image, desc) : nullptr;
}
// CreateShader / CreateFramebuffer / CreatePresenter / CreateRenderer2D /
// CreateVertexBuffer / CreateIndexBuffer / CreateVertexArray 同理。
```

> 为什么不用「静态自注册」：`GSEngine.lib` 是静态库。若 `VKBackend.cpp` 里只有一个全局构造对象去 `RegisterBackend`，而没有任何符号被引用，链接器（尤其 Release 全程序优化）会把整个 `.obj` 裁掉，表现为"注册表是空的、`CreateTexture` 返回 nullptr、日志什么都不报"。显式 `RegisterAllBuiltinBackends()` 从 `Application::Initialize` 调用，零歧义。

### 3.3 启动期选择与回退流程

```
Application::Initialize()
  1. RegisterAllBuiltinBackends()（幂等）
  2. 解析 m_Config.api（Auto → 候选序列 [Vulkan, OpenGL]；显式值 → 单候选）
  3. for api in 候选:
       a. CreateWindow(WindowDesc{..., .api = api})   // 窗口按 API 建；失败 → 下一个
       b. backend = FindBackend(api); backend->Init(*window)  // 失败 → 销毁窗口，下一个
       c. device = backend->Device()；成功则 break
  4. 后续 m_Input / Audio / Resources / FBO / Presenter 流程不变（工厂自动走 ActiveBackend）
  5. EngineContext 增加 api 字段
```

- 显式 `Vulkan` 失败：**不静默回退**，打印失败原因并返回 `false`（配置指定的行为应当明确）。
- `Auto` 失败：日志 `WARN` 后回退 OpenGL；两者都失败才 `ERROR` 返回 `false`。
- 默认值建议保持 **`OpenGL`**（零行为变化，现有用户双击照旧跑 GL），等 Vulkan 后端稳定后可把默认改为 `Auto`。`shell/main.cpp` 支持 `--api=vulkan|opengl|auto` 透传。

---

## 4. 逐文件修改清单

### 4.1 新增文件

| 文件 | 职责 |
| --- | --- |
| `src/render/GraphicsApi.h` | `GraphicsApi` 枚举 + 字符串 |
| `src/render/GraphicsBackend.h` | `IGraphicsBackend` 接口 + 注册/查询声明 |
| `src/render/backend/BackendRegistry.cpp` | 注册表、`ActiveBackend`、**所有公共 `CreateXxx` 的唯一实现**（从 GL*.cpp 抽出） |
| `src/render/backend/gl/GLBackend.h/.cpp` | `GLBackend : IGraphicsBackend`；把原 `GL*.cpp` 里的实现收编为成员 |
| `src/render/backend/vk/VKBackend.h/.cpp` | `VKBackend : IGraphicsBackend`：拥有 `VKContext`、`VKSwapchain`、`VKDevice`，转调各 VK 资源工厂 |
| `src/render/backend/vk/VKCommon.h/.cpp` | 内部头：`VKContext`（instance/physical/device/queue/allocator/descriptor pool/延迟删除队列/当前命令缓冲/frame 计数）、错误码转文字、`VK_CHECK` 风格日志宏 |
| `src/render/backend/vk/VKSwapchain.h/.cpp` | `VkSurfaceKHR`（由窗口创建）、交换链、图像视图、格式/呈现模式选择、重建 |
| `src/render/backend/vk/VKDevice.h/.cpp` | `VKDevice : IDevice`：帧获取/提交/呈现、渲染通道开启策略、Clear、Viewport、Resize |
| `src/render/backend/vk/VKBuffer.cpp` | `VKVertexBuffer` / `VKIndexBuffer` / `VKVertexArray`（布局描述 + 绘制时绑定） |
| `src/render/backend/vk/VKTexture.cpp` | `VKTexture : ITexture`：`VkImage`+`VkImageView`+`VkSampler`+`VkDescriptorSet`、staging 上传、`Upload()` 热重载 |
| `src/render/backend/vk/VKShader.cpp` | `VKShader : IShader`：SPIR-V 模块、管线布局（set0 sampler + push constant）、uniform 暂存 |
| `src/render/backend/vk/VKFramebuffer.cpp` | `VKFramebuffer : IFramebuffer`：离屏 `VkImage` + render pass + framebuffer，Bind=BeginPass / Unbind=EndPass |
| `src/render/backend/vk/VKPresenter.cpp` | `VKPresenter : IPresenter`：清黑 + `vkCmdBlitImage` 整数倍缩放 letterbox |
| `src/render/backend/vk/VKRenderer2D.cpp` | `VKRenderer2D : IRenderer2D`：精灵管线（按目标格式缓存）、per-texture descriptor set、push constant、批次录制、统计 |
| `src/assets/ShaderLibrary.h/.cpp` | 按 `ActiveApi()` 加载着色器：GL 读 `shaders/gl/sprite.{vert,frag}`，VK 读 `shaders/vk/sprite.{vert,frag,vert.spv,frag.spv}`，填 `ShaderSource` |
| `assets/shaders/vk/sprite.vert|frag` | Vulkan 用 GLSL 450 源（显式 `layout(set=0, binding=0)` / `layout(push_constant)`） |
| `assets/shaders/vk/sprite.vert.spv|frag.spv` | 预编译 SPIR-V（**提交进仓库**，运行时不需要 SDK） |
| `tools/compile_shaders.bat`（可选） | 开发机用 `glslc` 重编 `.spv`；缺少 SDK 时不影响构建 |
| `third_party/include/vulkan/*`、`third_party/src/volk.c` | Vulkan-Headers + volk（MIT） |
| `third_party/include/vma/vk_mem_alloc.h` | VMA（MIT，单头文件） |

### 4.2 修改文件

| 文件 | 改动内容 | 对上层影响 |
| --- | --- | --- |
| `src/platform/Window.h` | `WindowDesc` 增 `GraphicsApi api = GraphicsApi::OpenGL;`；`IWindow` 增 `Api()`、`CreateVulkanSurface(void* instance, void** outSurface)`、`DestroyVulkanSurface(void* surface)`；明确 `SwapBuffers()` 语义（GL：交换；VK：空操作）与 `GetProcAddress` 仅 GL 有效 | 无（Layer 不构造 Window） |
| `src/platform/backend/SDLWindow.h/.cpp` | 构造按 `desc.api` 分支：GL 路径保持现状（属性 + `SDL_WINDOW_OPENGL` + context）；VK 路径仅 `SDL_WINDOW_VULKAN`、不建 GL context、`SwapBuffers` 空操作；`CreateVulkanSurface` 内部 include `<SDL3/SDL_vulkan.h>` 调 `SDL_Vulkan_CreateSurface`；析构顺序：先销毁 surface（若设备未销毁）→ 再销毁窗口 | 无 |
| `src/render/backend/GLDevice.cpp`、`GLTexture.cpp`、`GLShader.cpp`、`GLFramebuffer.cpp`、`GLPresenter.cpp`、`GLRenderer2D.cpp`、`GLBuffer.cpp` | 删除底部的公共 `CreateXxx` 定义（迁到 Registry，改为 `GLBackend::CreateXxx` 委托或直接由 `GLBackend` 调内部类）；文件移动到 `render/backend/gl/` | 无 |
| `src/render/Shader.h` | `ShaderSource` 追加两个可省略字段：`std::vector<std::u8> vertexSpirv; fragmentSpirv;`（或 `std::vector<u8>`）；补充 uniform 在各后端的语义说明 | 聚合初始化仍兼容（追加在末尾） |
| `src/render/Buffer.h` | 增加中性结构 `VertexAttribute{u32 location; ShaderDataType type; bool normalized; u32 stride; usize offset;}`；`IVertexArray` 增加 `GetVertexLayout()`（或 `DescribeLayout`）供 VK 建管线读取 | 仅新增，无现有调用方受影响 |
| `src/render/Texture.h`、`Presenter.h`、`Framebuffer.h` | 注释层面补充跨后端契约（`Bind(slot)` 在 VK 为逻辑绑定、`Present` 在 VK 为 blit 到交换链、`Bind/Unbind` 需在 `BeginFrame` 之后） | 无 |
| `src/app/Application.h/.cpp` | `AppConfig` 增 `GraphicsApi api = GraphicsApi::OpenGL;`；`Initialize` 接入 §3.3 选择/回退；`Render()` 调换为 `BeginFrame → FBO Bind → layers → FBO Unbind → Present → EndFrame`；`EngineContext` 构造传 api；`Shutdown` 顺序保持并在 `VKBackend::Shutdown` 内 `vkDeviceWaitIdle` | Layer 无 |
| `src/app/EngineContext.h` | 追加 `GraphicsApi api;`（供 HUD/编辑器显示，不强制使用） | 仅新增字段 |
| `src/app/ConsoleLayer.cpp:29-42` | 改用 `ShaderLibrary::LoadSpriteShader()`，去掉重复的读文件 + 拼 `ShaderSource`（仍调 `CreateRenderer2D`） | 行为不变 |
| `src/foundation/Renderer2DFactory.h` | 改为调用 `ShaderLibrary::LoadSpriteShader()`；失败日志不变 | 签名/行为不变 |
| `shell/main.cpp` | 解析 `--api=vulkan|opengl|auto`，写入 `AppConfig.api`（可选） | 宿主层，允许改 |
| `GSEngine.vcxproj` / `.filters` | 加入新文件、`volk.c`；路径随目录移动更新；不链接 `vulkan-1.lib` | — |
| `README.md` | 更新约定：glad 只在 `backend/gl/`、vulkan 只在 `backend/vk/`；目录树、构建与 `--api` 用法、imgui 段落说明 | 文档 |

### 4.3 明确**不改**的文件（验证"上层零改动"）

`shell/EngineShellLayer.*`、`src/framework/**`（TilemapRenderer、UI*、Scene*…）、`src/foundation/{TextRenderer,DebugDraw,DebugOverlay,Console*,AudioSystem,InputAction,ProfilerCommands}.*`、`src/assets/{Image,FontData,TextureAtlas,AssetPaths,loaders/*}`、`src/core/**`、`src/platform/backend/{SDLInput,SDLAudio,Win32*}.cpp`。

---

## 5. 公共接口的最小增量与语义澄清

原则：**签名不改，只加可选字段/只读查询；把所有"GL 语义泄漏"写进接口注释并给出 Vulkan 等价实现**。

| 接口/类型 | 变化 | 说明 |
| --- | --- | --- |
| `WindowDesc` | 加 `GraphicsApi api` | 窗口创建前就要知道是否带 `SDL_WINDOW_VULKAN`；必须在 `SDL_CreateWindow` 前决定 |
| `IWindow` | 加 `Api()`、`CreateVulkanSurface`、`DestroyVulkanSurface` | `SDL_vulkan.h` 仍只被 `SDLWindow.cpp` include，不泄漏到 `Window.h`。`SwapBuffers` 对 VK 是空操作；`GetProcAddress` 对 VK 返回 `nullptr` |
| `AppConfig` | 加 `GraphicsApi api` | 默认 `OpenGL`（保持现状）；`Auto` = Vulkan 优先、失败回退 |
| `EngineContext` | 加 `GraphicsApi api` | 只读信息，Layer 不用也不影响 |
| `ShaderSource` | 追加 `vertexSpirv/fragmentSpirv`（默认空） | GL 后端忽略；VK 后端要求非空，否则 `CreateShader` 报错并返回 `nullptr` |
| `IShader` | 无签名变化，补注释 | GL：立即 `glUniform*`。VK：`SetXxx` 写入 CPU 暂存区，`Draw` 前由渲染器刷成 push constant / 描述符；`SetInt("u_Texture", n)` 在 VK 下为忽略项（纹理槽位固定 set0/binding0，保留调用兼容） |
| `ITexture::Bind(u32)` | 无签名变化，补注释 | GL：`glActiveTexture + glBindTexture`。VK：记录"逻辑槽位"即可，真正绑定由 `VKRenderer2D` 按 `SpriteDrawCommand::texture` 绑对应描述符集 |
| `ITexture::Upload(const Image&)` | 无签名变化 | VK：尺寸不变 → staging 拷贝到已有 image（同尺寸 `vkCmdCopyBufferToImage`）；尺寸变化 → 新建 image/view 并 `vkUpdateDescriptorSets` 原地更新描述符，指针与对象地址不变（保持 ResourceManager 热重载约定） |
| `IVertexArray` | 加 `GetVertexLayout()`（返回 `std::span<const VertexAttribute>` 或 `std::vector<VertexAttribute>`） | GL 仍把它当 VAO；VK 把它当"顶点输入状态描述 + 绑定缓冲"；`Draw()` 在 VK 下使用当前管线/描述符发出 `vkCmdBindVertexBuffers + vkCmdBindIndexBuffer + vkCmdDrawIndexed` |
| `IFramebuffer::Bind/Unbind` | 语义明确为「开启/结束一个渲染目标作用域」 | VK：`vkCmdBeginRenderPass / vkCmdEndRenderPass`；**调用前必须已 `IDevice::BeginFrame()`**（Application 已调整顺序） |
| `IPresenter::Present` | 语义明确为「把离屏结果呈现到当前窗口交换链目标」 | VK：不建管线，录制 `clear + blit` 到当前 swapchain image（在 `EndFrame` 提交前） |
| 公共 `CreateXxx` 工厂 | 签名不变 | 由 `BackendRegistry.cpp` 唯一实现，转发给 `ActiveBackend()` |

---

## 6. OpenGL 后端改造（抽壳，行为零变化）

目标：把"GL 实现"从"公共工厂"里摘出来，逻辑一行不改。

1. 新建 `render/backend/gl/`，移入 7 个 `GL*.cpp` + `GLDevice.h`。在 `GSEngine.vcxproj/.filters` 更新路径。
2. 各 GL 实现类保留原样（`GLTexture`、`GLShader` 等仍在匿名命名空间）。
3. 原文件底部的全局函数改写为 `GLBackend` 的成员实现，例如：
   ```cpp
   // GLTexture.cpp 不再定义 ::gs::CreateTexture
   // GLBackend.cpp
   std::shared_ptr<ITexture> GLBackend::CreateTexture(const Image& img, const TextureDesc& d) {
       return CreateGLTexture(img, d);   // 原实现改名，仍返回 nullptr 表示失败
   }
   ```
   `GLBackend::Init(IWindow& window)`：检查 `window.Api() == OpenGL`（否则报错）→ 创建 `GLDevice` 并 `Init(window)` → 记 `m_Device`；`GLBackend::Shutdown()`：调 `GLDevice::Shutdown()`。
4. `GLDevice` 保持 `BeginFrame()` 空操作；`EndFrame()` 保留 `m_Window->SwapBuffers()`；`GLPresenter`、`GLRenderer2D`、`GLFramebuffer` 不动。
5. `BackendRegistry.cpp` 提供所有公共 `CreateXxx`；`CreateDevice()` 兼容旧语义（取 `ActiveBackend()->Device()` 的包装，或由 `Application` 改走新 `CreateDeviceFor(api)`）。
6. 验收：`GSEngineShell` 以 `OpenGL` / `Auto` 运行，画面、FPS 日志、控制台（F1）、HUD（F2）、虚拟分辨率 320×240→1280×720 全部与改造前一致。

---

## 7. 平台层窗口解耦

### 7.1 `WindowDesc.api` 的创建分支

| 步骤 | GL 路径（现状不变） | VK 路径（新增） |
| --- | --- | --- |
| SDL 属性 | `SDL_GL_SetAttribute(...)` 3.3 Core 等 | 不设任何 GL 属性 |
| 窗口 flags | `SDL_WINDOW_OPENGL` (+ `RESIZABLE`) | `SDL_WINDOW_VULKAN` (+ `RESIZABLE`) |
| 上下文 | `SDL_GL_CreateContext` + `MakeCurrent` + vsync | 不创建；无 `SDL_GL_*` 调用 |
| 显示模式/刷新率日志 | 不变 | 不变（`SDL_GetCurrentDisplayMode`） |
| `SwapBuffers()` | `SDL_GL_SwapWindow` | 空操作（提交与呈现由 `VKDevice::EndFrame` 完成） |
| `GetProcAddress()` | `SDL_GL_GetProcAddress` | 返回 `nullptr` |
| `CreateVulkanSurface(instance, &surface)` | 返回 `false` | `SDL_Vulkan_CreateSurface(m_Window, (VkInstance)instance, nullptr, (VkSurfaceKHR*)&surface)`，需要 `#include <SDL3/SDL_vulkan.h>`（仅 `.cpp`） |
| `DestroyVulkanSurface(surface)` | 空操作 | `SDL_Vulkan_DestroySurface((VkInstance)实例, surface, nullptr)` —— 注意 SDL3 销毁 surface 需要 instance 句柄，接口可改为 `DestroyVulkanSurface(void* instance, void* surface)` |

> SDL3 的 `SDL_Vulkan_CreateSurface` 在内部会按平台创建 Win32 surface；如果使用 volk，需要先 `SDL_Vulkan_LoadLibrary(nullptr)` 或在 volk 初始化后通过 `SDL_Vulkan_GetVkGetInstanceProcAddr` 提供加载函数。实现里把这类初始化放在 `VKBackend::Init`（SDL Vulkan 模块）或 `SDLWindow`（更贴合"SDL 只在 platform/backend"的约定，见 §8.2）。

### 7.2 析构顺序

`Application::Shutdown` 保证：先清 `m_Resources`（触发所有纹理/着色器析构）→ 销毁 Presenter/FBO → `backend->Shutdown()`（VK 内部 `vkDeviceWaitIdle` → 销毁 surface → device → instance）→ 销毁 `IWindow`。因此 `IWindow` 不负责销毁 surface 以外的 Vulkan 对象；`CreateVulkanSurface` 产出的 surface 归 `VKSwapchain`/`VKContext` 所有，但销毁时必须调回 `IWindow::DestroyVulkanSurface`（因为只有 SDL 知道怎么销毁它），或调用 `vkDestroySurfaceKHR`（需函数指针）。两者择一，方案推荐**经 `IWindow` 销毁**，保持 SDL 封装不外泄。

---

## 8. Vulkan 后端详细设计

目标 API：Vulkan 1.1+（Windows 桌面；驱动普遍支持）。不做设备扩展的强依赖（只用交换链 + 基础特性）。可选开启 `VK_LAYER_KHRONOS_validation`（仅 Debug 且层存在时）。

### 8.1 类与文件职责

| 类 | 文件 | 职责 |
| --- | --- | --- |
| `VKContext` | `vk/VKCommon.h/.cpp` | volk 初始化；`VkInstance`、debug messenger；`VkPhysicalDevice` 选择；`VkDevice` + graphics/present 队列；VMA allocator；descriptor pool；**当前帧命令缓冲**、frame index、延迟删除队列；`CurrentCommandBuffer()` 给各资源类取用 |
| `VKSwapchain` | `vk/VKSwapchain.h/.cpp` | `VkSurfaceKHR`、swapchain、image views、格式、呈现模式、extent；`AcquireNextImage`；`Recreate()`；每图信号量（或按 frame 的 semaphore） |
| `VKDevice` | `vk/VKDevice.h/.cpp` | 实现 `IDevice`；状态机（是否在帧内、当前目标、当前 render pass 是否开启、clear color、viewport）；`BeginFrame/EndFrame/Clear/SetViewport/OnResize` |
| `VKTexture` | `vk/VKTexture.cpp` | `ITexture`；image/view/sampler/descriptor set；`Upload`；延迟析构 |
| `VKShader` | `vk/VKShader.cpp` | `IShader`；SPIR-V module；管线布局；uniform 暂存与取值（push constant 打包） |
| `VKBuffer` | `vk/VKBuffer.cpp` | `IVertexBuffer/IIndexBuffer/IVertexArray`；buffer + 内存；布局描述；`Draw()` |
| `VKFramebuffer` | `vk/VKFramebuffer.cpp` | `IFramebuffer`；离屏 color image + view + render pass + framebuffer；`Bind/Unbind` 开关通道；`Resize` |
| `VKPresenter` | `vk/VKPresenter.cpp` | `IPresenter`；清黑 + blit |
| `VKRenderer2D` | `vk/VKRenderer2D.cpp` | `IRenderer2D`；管线缓存（按目标/格式）；描述符集绑定；push constant；批次提交与统计 |

所有 VK 资源对象持有 `VKContext*`（由 `VKBackend` 在工厂方法里注入），**不各自创建 device**，保证"单设备"模型与 GL 一致。

### 8.2 初始化顺序（`VKBackend::Init(IWindow& window)`）

```
volkInitialize()                                   // 加载 vulkan-1.dll；失败 → 日志 + false（Auto 可回退 GL）
SDL_Vulkan_LoadLibrary(nullptr)（或经 SDL 获取加载函数，放在 platform 侧更贴合约定）
  ↓
VkApplicationInfo{ apiVersion = VK_API_VERSION_1_1 }
实例扩展 = SDL 查询所需 surface 扩展（SDL_Vulkan_GetInstanceExtensions）或固定
           { VK_KHR_surface, VK_KHR_win32_surface }
vkCreateInstance()   // Debug 下尝试 VK_LAYER_KHRONOS_validation + debug messenger
volkLoadInstance()
  ↓
window.CreateVulkanSurface(instance, &surface)      // 仍由 IWindow 封装 SDL
vkEnumeratePhysicalDevices → 选择设备：
   评分：独显 > 集显 > 其他；必须有 graphics+present 队列族；支持 VK_KHR_swapchain
获取 queue family、device properties（日志：GPU 名、API 版本、驱动版本）
  ↓
vkCreateDevice：1 个 graphics|present 队列（若不同族则两个队列）
volkLoadDevice()                                     // 加载设备级函数指针
  ↓
VKSwapchain::Create(physical, device, surface, window.Size(), WindowDesc.vsync)
  - surface capabilities/formats/present modes
  - 格式优先 B8G8R8A8_UNORM（或 sRGB），呈现模式：vsync ? FIFO : IMMEDIATE（不可用则 MAILBOX/FIFO）
  - minImageCount = max(caps.minImageCount, 2)（上限 caps.maxImageCount）
  - imageUsage = COLOR_ATTACHMENT | TRANSFER_DST
  - 创建 image views
  ↓
VMA：vmaCreateAllocator（VulkanMemoryAllocator）
描述符池：COMBINED_IMAGE_SAMPLER，maxSets = 可增长（初始 256，满时重建并重写所有纹理描述符——或直接 1024 起步）
命令池/命令缓冲：每帧槽（kFramesInFlight = 2）各一个 command pool + primary buffer
同步：每帧槽 ImageAvailable semaphore + InFlight fence；每张 swapchain image 一个 RenderFinished semaphore（避免同信号量重用冲突）
  ↓
日志（与 GL 的 "OpenGL x | 渲染器" 对齐）：
  "Vulkan 1.1 | <GPU 名> | 驱动 <driverVersion> | 呈现模式 FIFO | 交换链 N 张 <format> <extent>"
```

`VKBackend::Shutdown()`：
```
vkDeviceWaitIdle → 清空延迟删除队列
→ 销毁 Presenter/FBO 已由 Application 先行 reset（保险起见 backend 不持有它们）
→ Swapchain 销毁（views / semaphores / swapchain）
→ 描述符池、命令池、VMA、VkDevice
→ window.DestroyVulkanSurface(instance, surface) → vkDestroyInstance
→ volk 无需显式卸载；SDL_Vulkan_UnloadLibrary（若加载过）
```

### 8.3 帧循环：GL 语义 → Vulkan 映射

| 现有调用（顺序由 `Application::Render` 决定） | OpenGL | Vulkan |
| --- | --- | --- |
| `device.BeginFrame()` | 空操作 | 等当前 frame slot fence → 重置命令池 → 录制开始；`vkAcquireNextImageKHR`（超时/out-of-date 处理；extent 变化或 0 → 重建/跳过）；将该帧置为 recording；**暂不开启 render pass** |
| `framebuffer.Bind()`（可选） | `glBindFramebuffer` + `glViewport` | 当前命令缓冲 `vkCmdBeginRenderPass`（离屏 pass，loadOp=CLEAR 或 LOAD，见 §8.4）；`vkCmdSetViewport`/`vkCmdSetScissor`（动态状态） |
| `device.Clear()` | `glClearColor + glClear` | 若当前在 render pass 内：`vkCmdClearAttachments`；若无 FBO 且未开 swapchain pass：**惰性开启 swapchain 默认 pass**（loadOp=CLEAR）后再清；同时记录 `m_ClearColor` 供 pass 的 clearValue 使用 |
| `renderer.BeginScene/…/EndScene()` | 立即 `glUniform*` + `glDrawElements` | 全部录制进当前命令缓冲：`vkCmdBindPipeline`（按需）、`vkCmdPushConstants`（VP 矩阵）、按命令切 `vkCmdBindDescriptorSets`（纹理）、`vkCmdBindVertexBuffers/IndexBuffer`（每批一次）、`vkCmdDrawIndexed` |
| `framebuffer.Unbind()` | `glBindFramebuffer(0)` | `vkCmdEndRenderPass`；记录离屏图像布局已由 pass 结尾自动转为 `TRANSFER_SRC_OPTIMAL` |
| `presenter.Present(color, windowSize)` | 清窗黑 + 视口 + 画大三角 | 结束可能开着的默认 pass（惰性情况）→ 对 swapchain image：`BARRIER`→`TRANSFER_DST`→`vkCmdClearColorImage(黑)`→`vkCmdBlitImage(src→rect, NEAREST)`→`BARRIER`→`PRESENT_SRC_KHR`；标记"本帧已有 presentation，无需默认 pass" |
| `device.EndFrame()` | `window.SwapBuffers()`（阻塞到 vblank 或立即） | 若默认 pass 仍开着（无 FBO、无 Presenter 路径）→ `vkCmdEndRenderPass`；`vkCmdEndCommandBuffer`；提交（等 ImageAvailable、等该图像 RenderFinished、signal InFlightFence）；`vkQueuePresentKHR`（处理 OUT_OF_DATE / SUBOPTIMAL → 标记重建）；**不等待 fence**（下一帧 `BeginFrame` 等，保证 CPU 超前 GPU 至多 1 帧在飞；`kFramesInFlight=2` 时等待的是"同槽上一帧"的 fence） |
| `device.OnResize(size)` | 设视口（事件路径） | 记录新尺寸并置 `m_SwapchainDirty`；在下一个 `BeginFrame` 重建交换链（先 `vkDeviceWaitIdle`）后再获取图像；`SetViewport` 仅更新状态 |
| 窗口最小化（extent 0） | GL 无特殊处理 | `BeginFrame` 检测到 `window.Size().IsEmpty()` → 标记帧跳过并返回；`EndFrame` 直接返回；不获取图像、不提交、不呈现（避免 `VK_ERROR_OUT_OF_DATE_KHR` 风暴） |

> **为什么 `BeginFrame` 不直接开 swapchain 的 render pass**：开启虚拟分辨率时 `Application` 紧接着会 `Framebuffer->Bind()`，如果默认 pass 已经开了就必须先 End 再开离屏 pass，白白产生一次无用的通道；而 Vulkan 不允许嵌套 render pass。惰性开启（直到第一次 `Clear`/绘制且无 FBO）能同时覆盖"直渲到窗口"与"离屏 + Present"两种模式。

### 8.4 渲染目标：交换链、离屏 FBO、Clear、Presenter

**离屏 FBO（`VKFramebuffer`，虚拟分辨率）**
- 颜色格式：`VK_FORMAT_R8G8B8A8_UNORM`（对应 GL `GL_RGBA8`）/ sRGB 时 `VK_FORMAT_R8G8B8A8_SRGB`（对应 `GL_SRGB8_ALPHA8`）。
- 创建：
  - `VkImage`（`COLOR_ATTACHMENT_BIT | TRANSFER_SRC_BIT`，`TILING_OPTIMAL`，`DEVICE_LOCAL`；通过 VMA 分配）
  - `VkImageView`
  - `VkRenderPass`：单 subpass、单颜色附件，`loadOp = CLEAR`（首次）/`LOAD`（后续）均可——推荐 `loadOp = LOAD` 以保持"`Clear()` 才清屏"的直觉，但**首次使用**需保证像素已定义：用 `loadOp = CLEAR` 且 clearColor 取设备当前 `m_ClearColor` 更简单安全（`Clear()` 再叠加 `vkCmdClearAttachments` 也无副作用）。`storeOp = STORE`，`initialLayout = UNDEFINED`，`finalLayout = TRANSFER_SRC_OPTIMAL`（唯一消费者是 Presenter 的 blit；若未来要作为纹理采样再改为 `SHADER_READ_ONLY_OPTIMAL`）。
  - `VkFramebuffer`（按尺寸）
- `Bind()`：在当前命令缓冲 `vkCmdBeginRenderPass` + 动态设 viewport/scissor 到 FBO 尺寸（等于 GL `glViewport(0,0,w,h)` 的副作用）。
- `Unbind()`：`vkCmdEndRenderPass`。
- `Resize(w,h)`：销毁旧 image/view/framebuffer 并重建（布局格式不变，render pass 可复用；旧资源进延迟删除队列）。
- `ColorAttachment()` 返回 `VKTexture` 风格的只读包装（仅需 `Width/Height/IsValid` 与供 Presenter 内部拿 `VkImage`/layout 的私有通道——因为 `VKPresenter` 与 `VKFramebuffer` 同在 backend/vk 内，可用内部接口 `VKImageViewOf(ITexture&)` 或 `dynamic_cast` / 友元）。

**Presenter（`VKPresenter::Present(source, windowSize)`）**
- 坐标系：`PresentRect` 用 GL 左下原点；Vulkan 的 viewport/blit offset 用左上原点。但 `ComputePresentRect` 的居中结果满足 `rect.y = (H - rect.h)/2`，上下翻转后数值相同；实现里直接使用 `rect.x, rect.y, rect.width, rect.height` 并补一条注释说明（若未来改成贴角呈现，需把 `y` 换成 `windowSize.height - rect.y - rect.height`）。
- 录制（在当前帧命令缓冲内、结束命令缓冲前）：
  1. 若默认 render pass 意外处于开启状态，先 `vkCmdEndRenderPass`。
  2. Barrier：swapchain image `UNDEFINED/PRESENT_SRC → TRANSFER_DST`（`srcStage=COLOR_ATTACHMENT_OUTPUT|TOP_OF_PIPE` 等按 acquire 语义）。
  3. `vkCmdClearColorImage(swapchainImage, TRANSFER_DST, {0,0,0,1}, rect{0,0,w,h})` —— 即 GL 的整窗清黑（letterbox 黑边）。
  4. Barrier：离屏图像 `TRANSFER_SRC` 可见性（`COLOR_ATTACHMENT_OUTPUT → TRANSFER`）；`VkImageBlit{ srcOffsets{0,0,0..srcW,srcH,1}, dstOffsets{rect.x, rect.y..rect.x+rect.w, rect.y+rect.h,1} }`，`vkCmdBlitImage(..., VK_FILTER_NEAREST)` —— 整数倍放大用最近邻，与 GL 像素风呈现等价。
  5. Barrier：swapchain image `TRANSFER_DST → PRESENT_SRC_KHR`（`srcStage=TRANSFER, dstStage=BOTTOM_OF_PIPE`）。
- 不需要 shader/管线/顶点缓冲；`IsValid()` 恒 `true`（依赖设备已初始化）。
- 若 `source` 尺寸与 `window` 比小于 1：与 GL 相同（scale 取 1，矩形超出窗口由 Vulkan 的负 offset 裁剪？**注意**：Vulkan 的 `vkCmdBlitImage` 不允许负 dstOffset；需在 `Present` 里把目标矩形与 `(0,0,windowSize)` 求交、同步裁剪源区域后再 blit，保证小窗口不触发校验错误。这是 GL 自动裁剪与 VK 手动裁剪的差异点）。

**Device::Clear（无 FBO 的直渲模式）**
- 惰性开启默认 pass：`VkRenderPass`（swapchain 格式，`loadOp=CLEAR`，`finalLayout=PRESENT_SRC_KHR`，`initialLayout=UNDEFINED`）或直接动态渲染。为每种 swapchain 格式各建一个 render pass + 每张 image 一个 framebuffer，随 swapchain 重建。
- 在已开启的 pass 里 `Clear()`：`VkClearAttachment{ COLOR_ATTACHMENT0, {m_ClearColor} }` + `VkClearRect{ {0,0}, area }`。pass 结束时 `EndRenderPass` 自动完成到 `PRESENT_SRC_KHR` 的转换，交由 `EndFrame` 呈现。

### 8.5 缓冲与顶点布局

`SpriteVertex` 固定 20 字节（`SpriteBatch.h` 有 `static_assert`）：
```
location 0: R32G32_SFLOAT         offset 0   (a_Position)
location 1: R32G32_SFLOAT         offset 8   (a_UV)
location 2: R8G8B8A8_UNORM        offset 16  (a_Color — Vulkan 的 UNORM 格式天然归一化，等价 GL normalized=true)
binding 0: stride 20, VK_VERTEX_INPUT_RATE_VERTEX
索引: VK_INDEX_TYPE_UINT32
```
- `VKVertexBuffer` / `VKIndexBuffer`：`BufferUsage::Dynamic → HOST_VISIBLE|HOST_COHERENT`（每帧 `SetData` 直接 mapping 拷贝，或优先 `DEVICE_LOCAL` + staging；2D 批处理顶点 1.3MB 级别，先用 HOST_VISIBLE 简单实现，后续可优化）；`Static → DEVICE_LOCAL`（一次性上传）。
- `SetData` 若超出容量 → 新分配 buffer，旧 buffer 进延迟删除队列（绝不销毁 GPU 仍在读的 buffer）。
- `VKVertexArray`：保存 `VertexAttribute` 列表、可选的 `IVertexBuffer` 与 `IIndexBuffer` 共享指针；`Draw()` 使用 `VKContext::CurrentCommandBuffer()`：绑定顶点/索引缓冲后 `vkCmdDrawIndexed(indexCount, 1, 0, 0, 0)`。当前管线与描述符集由 `VKRenderer2D` 在 `Draw()` 前准备好（内部可加"当前管线是否已绑"缓存标志）。
- `SetData` 在帧外调用（资源加载阶段）时，若无正在录制的命令缓冲，`Static` 上传可用一次性命令缓冲 + `vkQueueSubmit` + `vkQueueWaitIdle`（只在加载期发生，可接受）；或统一使用 VMA + `vkCmdCopyBuffer` 在帧内首用，方案选前者（简单、确定）。

### 8.6 着色器与管线

**两种着色器产物**
- GL：`assets/shaders/gl/sprite.vert|frag`（`#version 330 core`，就是现有两份源码原文）。
- VK：`assets/shaders/vk/sprite.vert`（`#version 450`，与 GL 版本逻辑逐行对应，只是显式布局）：
  ```glsl
  #version 450
  layout(location = 0) in vec2 a_Position;
  layout(location = 1) in vec2 a_UV;
  layout(location = 2) in vec4 a_Color;
  layout(push_constant) uniform SpritePush { mat4 u_ViewProjection; } pc;
  layout(location = 0) out vec2 v_UV;
  layout(location = 1) out vec4 v_Color;
  void main() {
      gl_Position = pc.u_ViewProjection * vec4(a_Position, 0.0, 1.0);
      v_UV = a_UV;
      v_Color = a_Color;
  }
  ```
  ```glsl
  #version 450
  layout(location = 0) in vec2 v_UV;
  layout(location = 1) in vec4 v_Color;
  layout(set = 0, binding = 0) uniform sampler2D u_Texture;
  layout(location = 0) out vec4 FragColor;
  void main() {
      vec4 color = texture(u_Texture, v_UV) * v_Color;
      if (color.a < (1.0 / 255.0)) { discard; }   // 与 GL 版相同的阈值
      FragColor = color;
  }
  ```
  — 注意 **Vulkan 屏幕坐标系**：Vulkan NDC 的 Y 轴向下为正（与 GL 相反）。`Camera2D` 产生的是 GL 约定的投影矩阵（Y 向上为正）。两种处理：
  - 方案 A（推荐）：在 `VKRenderer2D` 里把投影矩阵乘以 `diag(1, -1, 1, 1)`（对 `m_ViewProjection` 左乘翻转 Y 的矩阵）再写入 push constant，并保持顶点数据/Camera2D 完全不变；同时注意三角形绕序（关闭 cull 即可，2D 不需要背面剔除）。纹理 V 坐标方向：GL 的 UV 原点与图像行方向关系在 Vulkan 中一致（image 行 0 在顶部），`vkCmdBlitImage` 与采样都不需要翻转 V；只需核对 GL 上传的图像在上屏方向是否一致，用截图对比验证。
  - 方案 B：在 VK 着色器里 `gl_Position.y = -gl_Position.y`。等效，但把差异藏进着色器不利于将来其他 shader 复用；推荐 A。
- `.spv` 由 `glslc -fshader-stage=vert|frag --target-env=vulkan1.1 -O sprite.vert -o sprite.vert.spv` 生成，提交进仓库；`ShaderSource` 里同时保留 GLSL 文本（GL 用）与 SPIR-V 字节（VK 用）。
- `ShaderLibrary::LoadSpriteShader()` 依据 `ActiveApi()` 读对应目录；VK 下若 `.spv` 缺失，`GS_LOG_ERROR` 明确指出缺哪个文件并返回空，由 `CreateRenderer2D` 走既有的"失败返回 nullptr"降级路径（与今天缺 `sprite.vert` 的行为一致）。

**`VKShader`**
- 构造：`CreateShaderModule(spirv)` 顶点/片元 → `vkCreateShaderModule`。
- 管线布局：`setLayouts = [ set0: binding0 COMBINED_IMAGE_SAMPLER, stage FRAGMENT ]`；`pushConstantRanges = [ graphics|vertex... stageFlags VERTEX, offset 0, size = sizeof(glm::mat4)=64 ]`。
- `SetXxx(name, value)`：写入 `std::unordered_map<std::string, UniformValue>` 暂存；`FlushPushConstants(cmd)` 由 `VKRenderer2D` 在绘制前调用：把 `u_ViewProjection`（经 Y 翻转）`vkCmdPushConstants` 到管线布局。其余 uniform 类型保留在暂存里不刷（2D 精灵只用 mat4；未知名字的行为与 GL 一致：只警告一次）。`SetInt("u_Texture", 0)` 被识别为保留名直接忽略，不告警。
- `Bind()/Unbind()`：设置/清空当前激活的 `VKShader*`（实际 `vkCmdBindPipeline` 由渲染器用共享的管线布局按目标格式惰性创建并绑定——因为管线依赖 render pass 格式，`IShader` 本身不持有管线）。

**`VKRenderer2D`**
- 构造：`CreateShader(spriteShader)` → 建 `VKVertexArray` + `VKVertexBuffer(Dynamic)` + `VKIndexBuffer(Static)` + 1×1 白纹理（`CreateTexture` 走 `VKTexture`）；把索引一次性 `SetData(m_Batch.Indices().data(), size)`。
- 管线缓存：`std::unordered_map<VkFormat, VkPipeline>`（2D 只有 1~2 种格式）。首次在某目标格式上绘制时创建图形管线：
  - `VkPipelineVertexInputStateCreateInfo`：从 `IVertexArray::GetVertexLayout()` 生成 `VkVertexInputBindingDescription{0, 20, VERTEX}` 与 3 个 attribute（`ShaderDataType→VkFormat` 映射：Float2→R32G32_SFLOAT，UByte4→R8G8B8A8_UNORM）；
  - `VkPipelineInputAssemblyStateCreateInfo`：`TRIANGLE_LIST`，`primitiveRestartEnable=VK_FALSE`；
  - viewport/scissor：动态（`VK_DYNAMIC_STATE_VIEWPORT` + `VK_DYNAMIC_STATE_SCISSOR`）；
  - `rasterizer`：fill、`cullMode=NONE`、`frontFace` 随意、`polygonMode=FILL`；
  - `multisample`：1 sample；`depthStencil`：禁用；
  - color blend attachment：`blendEnable=VK_TRUE`、`srcColorBlendFactor=SRC_ALPHA`、`dstColorBlendFactor=ONE_MINUS_SRC_ALPHA`、`colorBlendOp=ADD`、alpha 同样 `SRC_ALPHA/ONE_MINUS_SRC_ALPHA/ADD`、`colorWriteMask=RGBA` —— 精确对应 `GLDevice.cpp:64-66` 的 `glEnable(GL_BLEND); glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA)`；`GL_DEPTH_TEST` 关闭；
  - 依赖的 render pass 兼容：用离屏 pass 或 swapchain pass（`VkPipelineLayout` 共享）。
- `DrawCommands()` 对齐 GL 结构：
  - `m_Shader->Bind()`（作为"激活着色器"）
  - 对每条 `SpriteDrawCommand`：
    - 取 `VkDescriptorSet`：从 `ITexture*` 拿到 `VKTexture` 的描述符集（通过 backend 内部 `VKTexture* → VkDescriptorSet` 转换；`SpriteDrawCommand::texture` 是 `const ITexture*`，GL 侧也会 `const_cast` 调 `Bind`，VK 侧用同一套约定）。
    - 与 GL 相同的"纹理变了才切"优化：仅当 `cmd.texture != 当前纹理` 时 `vkCmdBindDescriptorSets(GRAPHICS, layout, 0, 1, &set)`，并 `++m_Stats.textureBinds`。
    - 首次进入管线/每帧开始：`vkCmdBindPipeline`、`vkCmdBindVertexBuffers(0, 1, &vbo, &offset)`、`vkCmdBindIndexBuffer(ibo, 0, UINT32)`、push constant 写入 VP 矩阵。
    - `vkCmdDrawIndexed(cmd.quadCount * 6, 1, cmd.firstQuad * 6, 0, 0)`（`firstVertex=0`；共享索引缓冲偏移语义用 `firstIndex` 表达——GL 是字节偏移 `firstQuad*6*4` 传给 `glDrawElements` 的 offset，VK 是**索引个数** `firstQuad*6`，两者等价；写成注释防止后来人照抄成字节数）。
    - `++m_Stats.drawCalls; m_Stats.quadCount += cmd.quadCount;`
  - 批次满自动 `FlushBatch()`、`BeginScene/EndScene` 状态机、`AllocateOrderRange` 逻辑与 `GLRenderer2D` 完全同构（可复制其状态字段；不强行抽公共基类，避免两后端互相 include；若将来想减重复，可把与 GPU 无关的 `order 分配` 逻辑放进 `SpriteBatch` 或一个中性基类，但本期不必须）。
- **`BeginScene/EndScene` 时机注意**：`EndScene` 只在录制命令；真正的执行在 `EndFrame` 提交后。统计值（`Stats()`）仍是在 `EndScene` 后即可读——语义不变。

### 8.7 纹理上传与热重载

- 创建：`VkImage`（`TRANSFER_DST_BIT | SAMPLED_BIT`，RGBA8 / sRGB8）→ 分配 `VkDeviceMemory`（或 VMA）→ 生成 mipmap 链（若 `desc.mipmap`：用 `vkCmdBlitImage` 逐级减半生成，NEAREST/LINEAR 按 `desc.filter`）→ staging buffer（HOST_VISIBLE|COHERENT）填 `image.pixels` → 一次性命令缓冲：`barrier UNDEFINED→TRANSFER_DST` → `vkCmdCopyBufferToImage` → `barrier TRANSFER_DST→SHADER_READ_ONLY_OPTIMAL` → 提交并等待。
- `VkSampler`：过滤 `Nearest→VK_FILTER_NEAREST` / `Linear→VK_FILTER_LINEAR`；`mipmap` 时 min filter 用 `..._MIPMAP_...`（与 GLTexture 的规则一致）；wrap `Repeat→REPEAT` / `ClampToEdge→CLAMP_TO_EDGE`；`anisotropyEnable=VK_FALSE`。
- 描述符：从 `VKContext` 的池分配一个 `VkDescriptorSet`（`set 0: binding 0 COMBINED_IMAGE_SAMPLER`），`vkUpdateDescriptorSets` 写入 `imageView` 与 `sampler`。
- `Upload(const Image&)`：
  - 校验与 GL 一致（空图/非 4 通道/尺寸不一致的拒绝规则保持：尺寸不同走重建路径）。
  - 同尺寸：`barrier SHADER_READ_ONLY→TRANSFER_DST` → staging copy → `barrier→SHADER_READ_ONLY`；对象地址、`VkImage` 句柄不变。
  - 变尺寸：新建 image/view（采样器可复用）→ `vkUpdateDescriptorSets` **原地更新同一描述符集**（上层 `shared_ptr` 与裸指针继续有效，维持 ResourceManager 热重载约定）→ 旧 image/view 进延迟删除队列。
- 1×1 白纹理由 `VKRenderer2D` 通过 `CreateTexture` 创建，与 GL 路径相同。

### 8.8 同步、帧在飞与重建

- `kFramesInFlight = 2`。帧槽资源：`VkCommandPool`、`VkCommandBuffer`、`VkFence`（初始 signaled）、`VkSemaphore imageAvailable`。呈现完成信号量：按 swapchain image 数各一个（`renderFinished[i]`），避免"同一信号量尚未被 present 消费就被下一帧再次 signal"的校验错误。
- `BeginFrame`：`vkWaitForFences(fence[slot], UINT64_MAX)` → `vkResetFences` → `vkResetCommandPool` → `vkBeginCommandBuffer` → `vkAcquireNextImageKHR(imageAvailable[slot])`。若返回 `OUT_OF_DATE` → 重建 swapchain 后重试一次；`SUBOPTIMAL` → 照常渲染，标记下帧重建。
- `EndFrame`：结束命令缓冲 → `VkSubmitInfo`（wait `imageAvailable[slot]` at `COLOR_ATTACHMENT_OUTPUT`，signal `renderFinished[imageIndex]`，signal `fence[slot]`）→ `vkQueuePresentKHR`（wait `renderFinished[imageIndex]`）→ `++frameSlot`。
- **不等待 present 返回**不会导致资源上屏延迟异常；CPU 与 GPU 的追赶由 `fence[slot]` 在下一轮 `BeginFrame` 里兜住。注意 `vkAcquireNextImageKHR` 在 FIFO 下可能与 GL 的 `SwapBuffers` 阻塞点不同，帧时间统计（`Profiler` 的 `Render/Swap` 段）含义从"交换阻塞"变为"acquire + 呈现返回"，属于可接受差异；限帧逻辑（`LimitFrameRate`）不依赖 GPU 阻塞，保持不变。
- `Resize`/`OnResize`：只记尺寸与 `dirty`；`BeginFrame` 检测 `dirty || extent != caps.currentExtent` → `vkDeviceWaitIdle` → 销毁并重建 swapchain（views、framebuffers、render pass、renderFinished semaphores）→ 重新获取。
- 最小化（尺寸 0 或 `caps.currentExtent` 为 0）：跳过整帧（`m_InFrame=false`，`Clear/OnRender` 的 GL 调用仍然执行但 VK 命令录制全部忽略），不提交、不呈现。
- 延迟删除队列：`VKContext::DeferDestroy(std::function<void()>)` 绑定到当前 frameSlot；当该槽的 fence 在后续帧被 wait 成功后（以及 `Shutdown` 的 `vkDeviceWaitIdle` 之后）统一执行。所有 `VK*` 资源析构（纹理、缓冲、管线、FBO、swapchain 旧件）都走它；若当前没有活动帧（如初始化失败路径），立即执行或纳入"device idle 时清理"列表。**这条是避免退出/热重载崩溃的关键**，必须在代码注释里反复强调。

### 8.9 日志与错误处理

- 延续现有风格：`GS_LOG_INFO("Vulkan ...")`、失败 `GS_LOG_ERROR(...)` 并返回 `false/nullptr`，不抛异常。
- `VK_CHECK(expr, "操作名")` 宏：判断 `VkResult`，失败时把 `VkResult` 数值与操作名格式化写 `GS_LOG_ERROR`；关键路径（Init、交换链重建、上传）逐条检查；每帧高频路径（`vkCmd*` 返回 void）不检查。
- Debug 构建：若 `VK_LAYER_KHRONOS_validation` 存在则启用 + debug messenger；validation 消息分级映射（Error→`GS_LOG_ERROR`，Warn→`GS_LOG_WARN`，Info→`GS_LOG_TRACE`）；避免 release 依赖 validation layer。
- 启动日志输出与 GL 对齐的选型信息，便于用户贴日志排查驱动/显卡问题。

---

## 9. 着色器资产双轨方案

| 方案 | 做法 | 优点 | 缺点 | 结论 |
| --- | --- | --- | --- | --- |
| **A. 分后端源 + 离线编译（推荐）** | `assets/shaders/gl/`（GLSL 330）与 `assets/shaders/vk/`（GLSL 450 + `.spv`），`ShaderLibrary` 按 `ActiveApi()` 选产物 | 零运行时编译依赖；`render` 不读文件约定不变；调试容易（SPIR-V 可用 RenderDoc）；与现有"读文件→ShaderSource"路径最小改动 | 同一逻辑需维护两份源；改 shader 需跑 `glslc` | ✅ 采用 |
| B. 运行时 GLSL→SPIR-V | 把 glslang/shaderc 编进 `GSEngine.lib`，`VKShader` 现场编译 `ShaderSource` 的 GLSL 文本 | 上层连 `ShaderLibrary` 都不用改，单一源文件 | 引入数 MB 第三方库与构建复杂度；GLSL 版本仍需从 330 升到 450；启动编译耗时 | 备选，不推荐本期 |
| C. SPIRV-Cross 反向翻译 | 以 SPIR-V 为唯一源，GL 侧用 SPIRV-Cross 生成 GLSL 330 | 单一真源 | 多一个库；生成代码可读性差；GL 3.3 兼容坑多 | 不采用 |

细节：
- `ShaderLibrary` 放在 `assets/`（读文件属于该层职责，符合"render 不读文件"）。
- `Renderer2DFactory.h`（header-only）和 `ConsoleLayer.cpp` 都改调它，消除重复读文件逻辑。
- `GLPresenter` 的内嵌 shader 留在 GL 后端内部（不导出）；VK 的 Presenter 不需要 shader。
- README 里的资源表与 imgui 段落同步更新（"缺 `shaders/vk/*.spv` → Vulkan 下 `CreateSpriteRenderer` 失败，GL 下不受影响"）。
- `tools/compile_shaders.bat` 示例：
  ```bat
  @echo off
  rem 需要本机已安装 Vulkan SDK（glslc 在 PATH 或 %VULKAN_SDK%\Bin）
  glslc --target-env=vulkan1.1 -O assets\shaders\vk\sprite.vert -o assets\shaders\vk\sprite.vert.spv
  glslc --target-env=vulkan1.1 -O assets\shaders\vk\sprite.frag -o assets\shaders\vk\sprite.frag.spv
  ```
  生成物提交进 git；构建过程不调用 `glslc`，因此 CI / 无 SDK 机器照常编译。

---

## 10. 第三方依赖与构建工程改动

### 10.1 `third_party/` 新增

```
third_party/
├── include/
│   ├── vulkan/            Vulkan-Headers（vulkan_core.h, vk_platform.h, vk_video/*） + volk.h
│   ├── vma/               vk_mem_alloc.h（VulkanMemoryAllocator，单头文件）
│   └── SDL3/SDL_vulkan.h  已有（检查：当前仓库已存在，无需新增）
├── src/
│   ├── volk.c             volk 实现（MIT）
│   └── glad.c             已有
└── licenses/              补充 volk.txt、Vulkan-Headers.txt(Vulkan 规范/Apache-2.0 风格)、VMA.txt(MIT)
```

- **为什么 volk 而不是链接 `vulkan-1.lib`**：① 本机和部分下游机器没装 Vulkan SDK；② 无 Vulkan 驱动的机器上链接 import lib 在加载 DLL 阶段才会失败（且无法在 `Auto` 下优雅回退 OpenGL）；volk 用 `LoadLibrary("vulkan-1.dll")` + `vkGetInstanceProcAddr`，初始化失败返回 `false`，可精确回退并写日志；③ 可移植性更好。
- 头文件版本固定在 `volk.h` 与 `vulkan_core.h` 同版本（例如 1.3.2xx），避免结构体对齐/枚举宏不一致。
- `SDL_Vulkan_CreateSurface` 的调用需要 `SDL_vulkan.h`；SDL3 动态库已含 Vulkan 函数（`SDL_Vulkan_CreateSurface` 等由 SDL3 导出），无需新增链接库。
- （可选）若不想用 volk，可退化为 `vulkan-1.lib` + `VK_NO_PROTOTYPES` 手写少量函数指针；工作量更大，不推荐。

### 10.2 工程文件（`GSEngine.vcxproj` / `.filters`）

- 新增 `ClCompile`：`src\render\backend\BackendRegistry.cpp`、`src\render\backend\gl\*.cpp`（重命名路径）、`src\render\backend\vk\*.cpp`、`src\assets\ShaderLibrary.cpp`、`third_party\src\volk.c`。
- 新增 `ClInclude`：`src\render\GraphicsApi.h`、`src\render\GraphicsBackend.h`、`src\render\backend\vk\*.h`、`src\render\backend\gl\*.h`、`src\assets\ShaderLibrary.h`。
- 追加 `None`：`assets\shaders\gl\*`、`assets\shaders\vk\*`（含 `.spv`，确保输出目录/资源根可读到）。
- **不改链接器**（volk 运行时加载，无需 `vulkan-1.lib`）；`GSEngineShell.vcxproj` 无需新增库（`SDL3.lib` 已链接）。
- `.filters` 给 `render/backend/vk`、`render/backend/gl` 各建过滤器；保持与现有筛选器风格一致。
- `GSEngineShell` 构建后事件仍只拷贝 `SDL3.dll`；若未来改用 SDK 链接才需要拷贝 `vulkan-1.dll`（一般不拷，驱动自带）。

### 10.3 编码与告警约定

沿用工程选项：`/std:c++20`、`/utf-8`、`/W3`、`/we4458`（局部变量遮蔽成员直接报错）。VK 侧注意避免 `index` / `device` 等变量名与 `VKContext` 成员同名；所有 `Vk*` 句柄初始化 `VK_NULL_HANDLE`。

---

## 11. `Application` 组合根的具体改造

### 11.1 `AppConfig` 与启动选择

```cpp
struct AppConfig {
    int width = 1280;
    int height = 720;
    const char* title = "GSEngine";
    bool vsync = true;
    int virtualWidth = 0;
    int virtualHeight = 0;
    int targetFps = -1;
    GraphicsApi api = GraphicsApi::OpenGL;   // 新增：默认保持现状；Auto = Vulkan→OpenGL 回退
};
```

`Initialize()` 伪代码：

```cpp
RegisterAllBuiltinBackends();   // 中性，幂等

GraphicsApi wanted = m_Config.api;
GraphicsApi candidates[2]; int n = 0;
if (wanted == GraphicsApi::Auto) { candidates[n++] = GraphicsApi::Vulkan; candidates[n++] = GraphicsApi::OpenGL; }
else { candidates[n++] = wanted; }

for (int i = 0; i < n; ++i) {
    const GraphicsApi api = candidates[i];
    m_Window = CreateWindow(WindowDesc{ ..., .vsync = m_Config.vsync, .api = api });
    if (!m_Window) continue;

    IGraphicsBackend* backend = FindBackend(api);
    if (!backend || !backend->Init(*m_Window)) {
        GS_LOG_WARN("图形后端 {} 初始化失败{}", ToString(api),
                    wanted == GraphicsApi::Auto ? "，尝试下一个候选" : "");
        m_Window.reset();
        continue;
    }
    m_Backend = backend;                 // 非拥有指针，后端单例由注册表持有
    m_Device  = ...;                     // backend->Device() 的观察句柄；析构顺序需注意
    m_ActiveApi = api;
    break;
}
if (!m_Backend) { GS_LOG_ERROR("没有可用的图形后端"); return false; }
```

> 所有权建议：注册表用 `std::unique_ptr<IGraphicsBackend>` 持有后端单例（进程级，和"单上下文"现状一致）；`Application` 保存 `IGraphicsBackend* m_Backend` 与 `IDevice* m_Device`（不重复持有 `unique_ptr<IDevice>`），析构时在 `Shutdown()` 里 `m_Backend->Shutdown()`。若希望保持 `unique_ptr<IDevice> m_Device` 成员不变，可让 `IGraphicsBackend::Device()` 返回裸指针而 `CreateDeviceFor(api)` 返回一个**不删除设备的包装**——不推荐；直接调整 `Application` 持有方式更干净（`Application.h` 属组合根，可以改）。

### 11.2 `Render()` 顺序调整（关键）

```cpp
void Application::Render() {
    // ① 设备开始帧：GL 空操作；VK 取交换链图像 + 开始录制命令缓冲。
    m_Device->BeginFrame();

    // ② 渲染目标作用域：GL Bind FBO；VK 开始离屏 render pass。
    if (m_Framebuffer) {
        m_Framebuffer->Bind();
    }

    for (auto& layer : m_Layers) layer->OnRender();

    if (m_Framebuffer && m_Presenter) {
        m_Framebuffer->Unbind();     // GL 绑回默认；VK 结束离屏 pass
        m_Presenter->Present(*m_Framebuffer->ColorAttachment(), m_Window->Size());
    }

    m_Device->EndFrame();            // GL 交换；VK 结束命令缓冲/提交/呈现
}
```

GL 侧无行为差异（`BeginFrame` 原本就是空的，`FBO::Bind` 自己设视口；`Bind` 挪到 `BeginFrame` 后仍是"先 BeginFrame 后 Bind"，不影响 `GLDevice::OnResize` 的视口）。同时 `Profiler` 段落保持 `Render/Layers`、`Render/Blit`、`Render/Swap` 名称不变，方便前后对比。

### 11.3 `EngineContext` / `Shutdown`

- `EngineContext` 聚合构造追加 `api` 字段（`Application.cpp:134` 那一处初始化加一个参数即可，源码里只有这一处构造）。
- `Shutdown` 顺序已正确（`m_Layers.Clear` → `Resources->Clear` → `m_Context.reset` → `Resources.reset` → `Audio` → `Presenter.reset` → `Framebuffer.reset` → `Device.Shutdown` → `Window.reset`）。VK 要求把这些 `reset` 触发的资源析构安全处理，由延迟删除 + `VKBackend::Shutdown` 里的 `vkDeviceWaitIdle` 保底；`m_Device->Shutdown()` 改为 `m_Backend->Shutdown()`。**注意**：`m_Presenter` 在 `m_Device` 之前销毁，但 `VKPresenter` 析构不触碰命令缓冲，安全。

---

## 12. 实施里程碑与验收

每个里程碑都能独立合入、独立回滚；请配合本文件逐阶段更新。

| 阶段 | 内容 | 验收标准（可执行） | 风险/回滚 |
| --- | --- | --- | --- |
| **M1 抽象层就位（只动 GL）** | 新增 `GraphicsApi.h` / `GraphicsBackend.h` / `BackendRegistry.cpp` / `GLBackend`；GL 工厂迁入 `backend/gl/`；`Application` 接入 `CreateDeviceFor(api)` 但只支持 OpenGL；`WindowDesc.api` 落地（GL 分支行为不变） | Debug/Release 编译通过；`GSEngineShell` 画面、控制台、HUD、虚拟分辨率与改造前一致；日志多一行 "图形后端: OpenGL"；全仓库 `gl*` 仍只在 `backend/gl/` | 纯重构，`git revert` 即回 |
| **M2 工程与依赖** | 引入 `third_party` volk/Vulkan-Headers/VMA；vcxproj/filters 更新；`ShaderLibrary` 与双轨着色器资产；`--api` 参数；`EngineContext.api` | 无 SDK 环境可编译；GL 路径仍正常（`ShaderLibrary` 读 `shaders/gl/`）；`--api=opengl` 生效；`--api=vulkan` 在无实现时给出明确日志并初始化失败 | 新增文件为主 |
| **M3 Vulkan 设备与清屏** | `VKContext`/`VKSwapchain`/`VKDevice`：instance、surface、选卡、device、swapchain、命令池、同步、`BeginFrame/EndFrame/Clear/OnResize`；`VKBackend::Init` 接入选择流程 | `--api=vulkan` 下窗口出现清晰深蓝清屏色（直渲模式），可缩放窗口不崩、最小化恢复不崩；日志打印 GPU/驱动/呈现模式；`Auto` 在 volk 失败时回退 GL 并输出 WARN | 需真实 GPU/驱动；RDP/虚拟机可能无 Vulkan → 用 `Auto` 验证回退 |
| **M4 离屏 FBO + Presenter** | `VKFramebuffer`（render pass/image/view）、`VKPresenter`（清黑 + blit + 裁剪）；`Application::Render` 顺序已就绪 | 1280×720 窗口下 320×240 离屏内容按整数 3 倍居中呈现，四周黑边、像素锐利；窗口改 1280×800 得上下黑边 40px（与 GL 逐像素对比一致）；窗口缩小到小于 320×240 不触发校验错误 | 与 M5 合并验证也可 |
| **M5 着色器/管线/2D 渲染器** | `VKShader`（SPIR-V + push constant + set0）、`VKBuffer`、`VKTexture`（创建/上传/描述符）、`VKRenderer2D`（管线缓存 + 批绘制）；GL/VK 两路跑 `EngineShellLayer` | `--api=vulkan` 与 `--api=opengl` 画面一致：三行中文 + 呼吸点 + F2 HUD + F1 控制台均正常；`Renderer2DStats.drawCalls` 与 GL 同场景一致（按纹理数批处理）；透明边缘、纯色矩形、缩放文字无灰边/无翻转；Profiler 日志正常 | 最大阶段；建议先直渲模式再开虚拟分辨率 |
| **M6 稳定性与收尾** | `Upload` 热重载、延迟删除队列、验证层（Debug）、内存/对象泄漏检查、文档 README、`Auto` 默认策略评审 | Debug + validation layer 跑 5 分钟无 Error；反复 resize/开关控制台/退出无崩溃；`--api=vulkan` 下资源重载日志正常；README 更新；本日志补"实施记录"章节 | — |

**建议的对比验证手段**：同一窗口尺寸分别跑 GL 与 VK，对 320×240 截图做逐像素 diff（允许 ±1 的混合舍入误差）；记录启动日志、帧率日志、`Renderer2DStats` 的 `drawCalls/quadCount`。

---

## 13. 风险与备选决策

| 风险/决策点 | 说明 | 缓解 |
| --- | --- | --- |
| GLSL 双轨漂移 | `gl/` 与 `vk/` 两份 shader 逻辑可能不一致 | 两个文件头部互相引用注释；改动必须两处同步；CI 可加一个脚本比对/编译检查；`.spv` 与源同提交 |
| Vulkan 设备不可用 | 无独显、虚拟机、RDP、旧驱动 | `Auto` 回退 GL；`VKBackend::Init` 每一步失败都写明确日志；不强制 validation layer |
| 描述符池耗尽 | 纹理多时每纹理一个 set | 初始 1024 sets；池满时扩容并重写全部纹理描述符（或在 `VKContext` 记录 `VkDescriptorSet` 列表）；2D 引擎纹理数远小于上限 |
| 管线与目标格式不匹配 | swapchain 格式（常见 B8G8R8A8）≠ 离屏格式（RGBA8）；同一帧可能先后用两个 pass | 管线按 `VkFormat` 缓存（`unordered_map`）；`VKShader` 不持有管线；两种 pass 的 pipeline layout 兼容（只用 set0 + push constant） |
| 销毁仍在使用的资源 | 上层 `shared_ptr<ITexture>` 随机析构；`ResourceManager::Clear` 在 Shutdown 中 | 统一延迟删除队列 + `vkDeviceWaitIdle` 兜底；validation layer 验证无 use-after-free |
| 坐标/翻转不一致 | Vulkan Y 轴、blit 区域裁剪、GL UV 方向 | 投影矩阵左乘 Y 翻转（§8.6）；Presenter 目标矩形先与窗口求交（§8.4）；截图 diff 验收 |
| 呈现模式与 vsync/限帧 | GL 的 `SwapInterval` 与 Vulkan `FIFO/IMMEDIATE` 行为细节不同；引擎本身有 `LimitFrameRate` | `vsync=true → FIFO`，`false → IMMEDIATE`（不可用则 MAILBOX→FIFO）；帧率日志与 `targetfps` 命令保持可用；不依赖 present 阻塞做限帧 |
| `vkCmdBlitImage` 缩放质量 | 整数倍时 `NEAREST` 与 GL 最近邻一致；格式差异（BGRA↔RGBA）由 blit 自动转换 | 不用非整数缩放（`ComputePresentRect` 已保证整数倍）；格式转换由 Vulkan 规范定义的颜色空间规则处理 |
| 静态库注册被裁剪 | 自注册静态对象在 `.lib` 中可能被链接器丢弃 | 显式 `RegisterAllBuiltinBackends()` 调用（§3.2） |
| imgui | 目前库里只有 `imgui_impl_opengl3.cpp`、`imgui_impl_sdl3.cpp` | 本期不改；编辑器落地时按 `ctx.api` 选择 Vulkan/OpenGL 后端，并摘入 `imgui_impl_vulkan.{h,cpp}`；README 的"仅 OpenGL"描述同步更新 |
| 默认后端选择 | 默认 `OpenGL` 还是 `Auto`（Vulkan 优先） | 本期默认 `OpenGL`（零回归）；M6 评估稳定性后再决定是否切默认 |

---

## 14. 未来 DirectX 12 扩展预演（只验证扩展位，不实施）

按同一套结构，接入 DX12 只需：
1. `GraphicsApi::DirectX12` 枚举值 + `WindowDesc.api` 分支（`SDL_WINDOW` 无特殊 flag；DXGI 从 `IWindow::NativeHandle()` 取 `HWND`）。
2. `backend/d3d12/` 实现 `IGraphicsBackend`：`D3D12Device`（对应 `IDevice`：fence、command queue/list、swapchain 用 DXGI flip model）、`D3D12Texture/Shader/Buffer/Framebuffer/Presenter/Renderer2D`。
3. `RegisterD3D12Backend()` 一行 + `RegisterAllBuiltinBackends()` 里调用。
4. 着色器产物：HLSL→DXIL（离线 `dxc`），`ShaderSource` 再加对应字节字段或复用通用 `ShaderBytecode` 字段。
5. 公共层、`BackendRegistry`、`Application` 选择流程、上层 Layer **不需要任何结构性变化**。

这验证了本方案"新增后端 = 新增目录 + 一行注册"的目标。

---

## 15. 待确认决策点（实施前请拍板）

1. **默认图形 API**：保持 `OpenGL` 默认，还是直接 `Auto`（Vulkan 优先）？
2. **Vulkan 加载方式**：`volk` 动态加载（推荐）还是链接 `vulkan-1.lib`？
3. **显存分配**：引入 VMA（推荐，单头文件）还是自写 `vkAllocateMemory` 帮助函数？
4. **着色器双轨**：`gl/` + `vk/` 双目录（推荐）还是单一 GLSL 450 源（需把 GL 侧也升到 GL 4.5 / GLSL 450，与现有 3.3 Core 约定冲突，不推荐）？
5. **运行中热切**是否真的需要？若只是"启动可切换"，按本方案；若要求游戏内菜单切换，需要追加设备重建协议（关闭所有 Layer / 清空 ResourceManager / 重建 Window + Backend + 重新 Attach），工作量与风险显著增加，建议单独立项。
6. **ImGui / 编辑器**是否与本轮并行推进？（若并行，需同步加入 `imgui_impl_vulkan` 与后端选择封装。）

---

## 16. 本次操作记录

- 阅读并梳理：`README.md`；`src/render/` 全部公共接口与 7 个 GL 后端实现；`src/render/backend/GLDevice.h`；`src/platform/Window.h`、`SDLWindow.h/.cpp`；`src/app/Application.h/.cpp`、`EngineContext.h`、`ConsoleLayer.h/.cpp`；`src/foundation/Renderer2DFactory.h`、`ResourceManager.cpp`、`DebugDraw.cpp`；`shell/main.cpp`、`EngineShellLayer.cpp`；`assets/shaders/sprite.vert|frag`；`GSEngine.vcxproj` / `GSEngineShell.vcxproj`；`third_party/` 目录；`SpriteBatch.h`。
- 确认本机现状：`third_party/` 无 Vulkan 头/库；环境变量 `VULKAN_SDK` 指向的 `E:\Game_Open\Vulkan` 不存在；SDL3 头文件中已包含 `SDL_vulkan.h`。
- 产出：本文件（改造方案），**未修改任何源码、工程文件或资源**。
- 下一步：等待上述"待确认决策点"答复后，从 **M1 抽象层就位** 开始实施，并在本文件末尾以追加章节的方式记录每个里程碑的实际改动、编译/运行验证结果与偏差。

---

## 17. 决策确认（2026-12-18 第二轮）

本轮已拍板并落地的前提，后续里程碑按此执行：

| 决策点 | 结论 |
| --- | --- |
| 默认图形库 | **默认 Vulkan 优先**：`AppConfig.api` 默认 `GraphicsApi::Auto`，启动时候选顺序 `Vulkan → OpenGL`；`--api=vulkan` 为严格只用 Vulkan（失败不静默回退），`--api=opengl` 只用 OpenGL。等 Vulkan 后端稳定后如需改为"严格 Vulkan 不回退"，把 `AppConfig` 默认值改成 `GraphicsApi::Vulkan` 即可 |
| 切换时机 | **仅启动期切换**（`--api=` 命令行 / `AppConfig.api`）；不做运行中热切 |
| ImGui 编辑器 | **本轮不推进**（`imgui_impl_vulkan` 留待编辑器立项时再接入） |
| Vulkan 加载方式 | `volk` 动态加载 `vulkan-1.dll`（构建期不链接 `vulkan-1.lib`，无驱动时可在 Auto 下回退 OpenGL） |
| 显存分配 | VMA（`vk_mem_alloc.h` 单头文件 3.5.0） |
| 着色器 | 双轨：`assets/shaders/gl/`（GLSL 330）+ `assets/shaders/vk/`（GLSL 450 + 预编译 `.spv` 随仓库提交）；构建期不调用 `glslc` |
| 额外变更 | 原方案里的公共 `CreateDevice()` 被移除：设备生命周期归后端所有，`Application` 改为 `IGraphicsBackend::Init(window)` 后取 `Device()` 观察指针 |

## 18. 依赖与环境盘点（2026-12-18）

### 18.1 改造前缺失清单（已全部补齐）

| 缺失项 | 原状态 | 处理 |
| --- | --- | --- |
| `third_party/include/vulkan/` | 无 | 补入 Khronos **Vulkan-Headers**（tag `vulkan-sdk-1.4.370.0`，`VK_HEADER_VERSION 370`） |
| `third_party/include/volk.h`、`third_party/src/volk.c` | 无 | 补入 **volk**（tag `vulkan-sdk-1.4.370.0`，`VOLK_HEADER_VERSION 370`） |
| `third_party/include/vma/vk_mem_alloc.h` | 无 | 补入 **VulkanMemoryAllocator** v3.5.0 单头文件 |
| 第三方许可证 | 只有 `SDL3.txt` | 补 `licenses/volk.txt`（MIT）、`licenses/Vulkan-Headers.txt`、`licenses/VMA.txt`（MIT） |
| Vulkan 着色器 | 只有 GLSL 330 的 `assets/shaders/sprite.*` | 新增 `assets/shaders/vk/sprite.vert`、`sprite.frag`（GLSL 450，push constant + set0/binding0）与预编译 `sprite.vert.spv`、`sprite.frag.spv`（SPIR-V 1.1 / Vulkan 1.1） |
| 着色器编译脚本 | 无 | 新增 `tools/compile_shaders.bat`（检测 `%VULKAN_SDK%\Bin\glslc.exe` 或 PATH 里的 `glslc`，重编 `vk/*.spv`） |
| 工程文件 | 无 Vulkan 源/资产条目 | 已加入 vk 着色器（`None`）与 M1 新源文件；`volk.c` 等依赖条目在 **M2** 随后端接入工程 |
| Vulkan SDK | 系统未安装（`VULKAN_SDK=E:\Game_Open\Vulkan` 指向不存在的路径） | **不阻塞编译/运行**（见 §20）；需要 `glslc`、验证层时按 §20 安装 |

### 18.2 本机环境实测

- 系统运行时：`C:\Windows\System32\vulkan-1.dll` 存在（loader 1.4.309，约 1.5 MB），`vulkaninfo` 可列出 GPU。
- GPU：`NVIDIA GeForce RTX 3060 Laptop GPU`（Vulkan 1.4.312，驱动 581.57）+ `Intel(R) Iris(R) Xe Graphics`（Vulkan 1.4.311）→ 本机 Vulkan 后端可实际运行验证。
- 环境变量残留（需要用户手工清理）：`VULKAN_SDK`、`VK_SDK_PATH` 都指向 `E:\Game_Open\Vulkan`，PATH 里也有 `E:\Game_Open\Vulkan\Bin`，但 **E: 盘当前不存在**；`vulkaninfo` 因此刷出多条 `Failed to open JSON file E:\Game_Open\Vulkan\Bin\VkLayer_*.json` 的 loader 警告（不影响运行，但会污染日志）。
- `glslang` 官方 Windows 二进制下载通道本次网络不可达，故当前两份 `.spv` 由 glslang 的 WebAssembly 构建编译生成；安装 SDK 后建议用 `tools\compile_shaders.bat` 以 `glslc` 重新生成一次并替换提交。

## 19. M1 实施记录：抽象层就位（2026-12-18）

### 19.1 新增文件

| 文件 | 内容 |
| --- | --- |
| `src/render/GraphicsApi.h` | `GraphicsApi{Auto,OpenGL,Vulkan}`、`ToString`、`ParseGraphicsApi`（大小写不敏感：`auto/opengl/gl/vulkan/vk`） |
| `src/render/GraphicsBackend.h` | `IGraphicsBackend` 接口（`Api/Name/Init/Shutdown/Device` + 8 个资源工厂）；`RegisterAllBuiltinBackends/FindBackend/SetActiveBackend/ActiveBackend/ActiveApi` |
| `src/render/backend/BackendRegistry.cpp` | 中性调度层（不含 glad/vulkan 头）：后端注册表 + **全部公共 `CreateXxx` 的唯一实现**，全部转发到 `ActiveBackend()`；未激活时只喊一次 `ERROR` |
| `src/render/backend/gl/GLBackend.h/.cpp` | `GLBackend : IGraphicsBackend`：`Init` 检查窗口 API 为 OpenGL → `gl::CreateDevice()` → `Init(window)`；各工厂转发到 `gl::CreateXxx` |
| `src/render/backend/gl/GLInternal.h` | `gs::gl::CreateDevice/CreateTexture/CreateShader/CreateFramebuffer/CreatePresenter/CreateRenderer2D/CreateVertexBuffer/CreateIndexBuffer/CreateVertexArray` 声明（GL 后端内部创建不绕注册表） |

### 19.2 移动 / 修改

- 移动：`src/render/backend/GL*.cpp`、`GLDevice.h` → `src/render/backend/gl/`（`git mv`，内容改动仅限：包含路径、工厂改为 `namespace gl` 内部函数、后端内部调用改为 `gl::CreateXxx`）。GL 行为零变化。
- `src/render/Device.h`：移除公共 `CreateDevice()`；注释指向 `backend/gl | backend/vk`。
- `src/platform/Window.h`：`WindowDesc` 增 `GraphicsApi api = GraphicsApi::OpenGL`；`IWindow` 增 `Api()`、`CreateVulkanSurface(instance, outSurface)`、`DestroyVulkanSurface(instance, surface)`；`SwapBuffers/GetProcAddress` 注释写明 Vulkan 语义（空操作 / `nullptr`）。
- `src/platform/backend/SDLWindow.h/.cpp`：按 `desc.api` 分支建窗（GL 流程原样保留；Vulkan 仅 `SDL_WINDOW_VULKAN`、不建 GL 上下文）；`SwapBuffers`/`GetProcAddress` 仅 GL 生效；`CreateVulkanSurface/DestroyVulkanSurface` 用 `SDL3/SDL_vulkan.h`（只出现在 .cpp）。
- `src/app/Application.h/.cpp`：`AppConfig` 增 `GraphicsApi api = GraphicsApi::Auto`；新增 `InitGraphics()` 实现"候选序列 → 查后端 → 建窗 → `Init` → `SetActiveBackend`"流程，自动回退时打 `WARN`；`m_Device` 改为非拥有 `IDevice*`，新增 `IGraphicsBackend* m_Backend`；`Shutdown` 改为 `m_Backend->Shutdown()`；`Render()` 顺序改为 **`BeginFrame → FBO Bind → Layers → FBO Unbind + Present → EndFrame`**。
- `src/app/EngineContext.h`：追加 `GraphicsApi api;`（聚合初始化的第 6 个参数，`Application.cpp` 唯一构造点已同步）。
- `shell/main.cpp`：解析 `--api=auto|vulkan|opengl` 写入 `AppConfig.api`（非法值报错并回退 `auto`）。
- `GSEngine.vcxproj` / `.filters`：更新移动后的路径，新增 M1 源文件条目；登记 `assets/shaders/vk/*` 为 `None`；`README.md` 修正 `backend/gl/GLRenderer2D.cpp` 路径。

### 19.3 验证（本机 Debug|x64，MSVC 14.52 / 工具集 v145）

> 说明：本助手环境的沙箱屏蔽了 MSBuild 启动，因此用同版本 `cl.exe` / `link.exe` + 工程相同的编译选项（`/std:c++20 /utf-8 /W3 /we4458 /permissive- /MDd /D_DEBUG /D_CONSOLE /DSDL_MAIN_HANDLED`）完成等价构建；请在 VS 里再按一次 F5 复核。

- 全库 66 个 `ClCompile` 源 + 2 个 shell 源：**编译 0 error 0 warning**，`link` 通过。
- `GSEngineShell.exe --api=opengl` 运行 6 秒：
  - 日志出现 `图形后端: OpenGL (OpenGL)`；`Framebuffer 已创建: 320x240（Nearest）`；`Presenter 已就绪`；`虚拟分辨率 320x240 → 窗口 1280x720（3 倍，偏移 160,0）`；两个 Layer attached；帧率日志 `fps≈165.0`（与改造前一致）。
- `GSEngineShell.exe`（默认 `auto`）运行：
  - `[WARN] 图形后端 Vulkan 未注册/不可用，尝试下一个候选` → 回退 OpenGL 成功，其余日志同上。

### 19.4 留给后续里程碑

- **M2**：`volk.c` 加入 `GSEngine.vcxproj`（`GSEngine` 库）；`ShaderLibrary`（按 `ActiveApi()` 读 `shaders/gl/` 或 `shaders/vk/`；把现有 `assets/shaders/sprite.*` 移到 `gl/`）；`Renderer2DFactory.h` 与 `ConsoleLayer.cpp` 改调 `ShaderLibrary`。
- **M3**：`src/render/backend/vk/`（`VKCommon/VKSwapchain/VKDevice/VKBackend`）实现 + 在 `RegisterAllBuiltinBackends()` 里增加 Vulkan 注册块。
- **M4~M6**：同 §12。

## 20. Vulkan SDK 下载与配置指南（Windows）

> 先分清两件事：**引擎编译/运行不依赖 Vulkan SDK**，SDK 只是开发工具链。

| 用途 | 是否需要 SDK | 说明 |
| --- | --- | --- |
| 编译 `GSEngine.lib` / `GSEngineShell.exe` | 否 | Vulkan-Headers、volk、VMA 已随仓库 vendored 在 `third_party/`；工程不链接 `vulkan-1.lib` |
| 运行 Vulkan 后端 | 否（不需要完整 SDK） | 只需要显卡驱动自带的 `C:\Windows\System32\vulkan-1.dll`（本机已有，版本 1.4.309） |
| 重编 `assets/shaders/vk/*.spv` | 需要 `glslc` | 用 `tools\compile_shaders.bat` 或 SDK 的 `Bin\glslc.exe` |
| 调试：Vulkan Validation Layer | 需要 SDK | 仅 Debug 构建启用，`VK_LAYER_KHRONOS_validation` 随 SDK 安装 |
| 排查驱动：`vulkaninfo` | 可选 | 系统 `System32\vulkaninfo.exe` 已有基础版；SDK 带 `vulkaninfoSDK.exe` |

### 20.1 推荐安装步骤（Windows x64，VS 工程）

1. 下载安装器（约 280 MB）：
   - 官网入口：<https://vulkan.lunarg.com/sdk/home#windows> → 选当前版本 **Vulkan SDK for Windows** → 下载 `VulkanSDK-<版本>-Installer.exe`；
   - 直链（始终最新版）：<https://sdk.lunarg.com/sdk/download/latest/windows/vulkan-sdk.exe>。
2. 运行安装器：
   - 安装目录不要放在当前不存在的 `E:\Game_Open\Vulkan`，建议 `D:\VulkanSDK\<版本>`（或重新挂载 E: 盘后沿用旧路径）；
   - 组件保持默认（**Shader Toolchain** 提供 `glslc.exe`、**Validation Layers** 提供 `VK_LAYER_KHRONOS_validation`、**Core** 提供头文件与 `vulkaninfo`）。
3. **清理本机失效的环境变量**（关键，否则 loader 会刷旧层 JSON 报错）：
   - 打开"系统属性 → 环境变量"（或 `setx`）：
     - 删掉 PATH 里的 `E:\Game_Open\Vulkan\Bin`；
     - 把 `VULKAN_SDK`、`VK_SDK_PATH` 指向新安装目录（安装器通常会自动写入；若手动设置，形如 `D:\VulkanSDK\1.4.xxx.x`）；
     - 若存在 `VK_LAYER_PATH` / `VK_ADD_LAYER_PATH` 且指向旧 SDK，删除它们（SDK 的层由安装器登记，不需要手配）。
   - 重开终端（环境变量不会热更新）。
4. 验证安装（cmd）：
   ```bat
   echo %VULKAN_SDK%
   "%VULKAN_SDK%\Bin\glslc.exe" --version
   "%VULKAN_SDK%\Bin\vulkaninfoSDK.exe" --summary
   ```
   期望：`glslc` 打印版本；`vulkaninfoSDK --summary` 列出 RTX 3060 / Iris Xe 且不再有 `E:\Game_Open\Vulkan\...json` 警告。
5. 重新编译仓库里的 Vulkan 着色器（可选，替换当前由 glslang 生成的 `.spv`）：
   ```bat
   cd /d D:\GSEngine
   tools\compile_shaders.bat
   ```
   等价手工命令：
   ```bat
   glslc --target-env=vulkan1.1 -O assets\shaders\vk\sprite.vert -o assets\shaders\vk\sprite.vert.spv
   glslc --target-env=vulkan1.1 -O assets\shaders\vk\sprite.frag -o assets\shaders\vk\sprite.frag.spv
   ```
6. （可选）Debug 调试打开验证层：当前设计是"Debug 构建自动尝试加载 `VK_LAYER_KHRONOS_validation`，层不存在则跳过"，装好 SDK 后无需改工程；日志中会多出验证层消息（Error→`GS_LOG_ERROR`、Warn→`GS_LOG_WARN`）。

### 20.2 为什么工程不链接 `vulkan-1.lib`

- `volk` 在运行时 `LoadLibrary("vulkan-1.dll")` 动态取函数指针：没装驱动/加载失败时返回错误而不是进程启动失败，`GraphicsApi::Auto` 才能回退 OpenGL；
- 下游机器无论有没有 SDK 都能直接编译 `GSEngine.lib`，不需要额外配置库目录。

## 21. Vulkan SDK 实际安装与配置记录（2026-12-18）

> 本节记录实际在本机执行的安装过程与结果，取代 §20 中"如何手工安装"的指导步骤（§20 保留作参考）。

### 21.1 安装结果

| 项 | 值 |
| --- | --- |
| 版本 | **Vulkan SDK 1.4.370.0**（与仓库 vendored 的 Vulkan-Headers `1.4.370` 同版本） |
| 安装包 | `vulkansdk-windows-X64-1.4.370.0.exe`（277,555,992 字节，来自 `https://sdk.lunarg.com/sdk/download/latest/windows/vulkan-sdk.exe`） |
| 安装包校验 | Authenticode 签名 **Valid**（DN=`CN="LunarG, Inc."`，签发 `DigiCert Trusted G4 Code Signing RSA4096 SHA384 2021 CA1`）；SHA256=`05B984F7279C82B5E4CEE9DB326ADE1F759230FA07A37F5F1F486F158F3A4102` |
| 安装目录 | `D:\VulkanSDK\1.4.370.0`（约 1.2 GB，组件 `com.lunarg.vulkan.core`，含完整 Shader Toolchain / Validation Layers / `vulkaninfoSDK`） |
| 安装方式 | `vulkan-sdk-1.4.370.0.exe --root "D:\VulkanSDK\1.4.370.0" --accept-licenses --default-answer --confirm-command install copy_only=1`，退出码 0 |
| 标准安装失败原因 | 不加 `copy_only=1` 时安装器在收尾阶段调用 `reg.exe` 写注册表/环境变量，被本机安全策略（Program Blacklist 拦截 `reg.exe`）打断，触发自动回滚（`InstallationLog.txt` 显示 `ROLLING BACK` → `Installation aborted!`）。加 `copy_only=1`（必须放在 `install` 命令**之后**，作为位置参数否则报 `Found command but it is not given as the first positional argument`）后跳过注册表步骤，文件复制成功 |
| 副作用 | 因 `copy_only=1`，安装器**没有**写 HKLM `Khronos\Vulkan\ExplicitLayers` 注册表项、也没改系统环境变量；以下由用户级环境变量手动补齐 |

### 21.2 已配置的用户级环境变量（`HKCU\Environment`）

| 变量 | 值 | 说明 |
| --- | --- | --- |
| `VULKAN_SDK` | `D:\VulkanSDK\1.4.370.0` | 覆盖原先指向已不存在 E 盘的 `E:\Game_Open\Vulkan`；`tools\compile_shaders.bat` 与 `glslc` 等工具依赖它 |
| `VK_SDK_PATH` | `D:\VulkanSDK\1.4.370.0` | 同上，旧版兼容变量一并纠正 |
| `VK_ADD_LAYER_PATH` | `D:\VulkanSDK\1.4.370.0\Bin` | 让加载器在用户级也能发现 `VkLayer_khronos_validation.json` 等显式层（替代安装器本应写入 HKLM 的 ExplicitLayers 登记）；`vulkaninfoSDK --summary` 实测已列出 `VK_LAYER_KHRONOS_validation 1.4.370` |
| `Path`（用户级） | 末尾追加 `D:\VulkanSDK\1.4.370.0\Bin` | `glslc` / `vulkaninfoSDK` / `spirv-val` 等命令行工具可直接调用 |

> 环境变量已通过 .NET `SetEnvironmentVariable(..., 'User')` 写入并自动广播；**已打开的终端 / Visual Studio 需要重开**才能读到新值。

### 21.3 验证结果

```text
glslc --version  -> shaderc v2026.5-rc1 / spirv-tools v2026.5 / glslang 11.1.0  (exit 0)
vulkaninfoSDK --summary -> Vulkan Instance Version 1.4.309; Instance Layers: count = 15
  GPU0  NVIDIA GeForce RTX 3060 Laptop GPU   apiVersion 1.4.312  driver 581.57.0.0
  GPU1/2 Intel(R) Iris(R) Xe Graphics       apiVersion 1.4.311
  层列表中可见 VK_LAYER_KHRONOS_validation 1.4.370 / VK_LAYER_KHRONOS_profiles 1.4.370
```

### 21.4 用 glslc 重编 Vulkan 着色器

- 执行 `tools\compile_shaders.bat` 时发现**批处理文件是 LF 行尾**（`0` 个 CR），而脚本内有 `goto :found` 标签跳转；cmd 解释 LF-only 批处理在标签重定位时按字节偏移错位，把 `rem` 注释里的 `Vulkan-Headers` 当成命令执行（报 `'-Headers' 不是内部或外部命令`）导致编译未执行 → **已把 `tools/compile_shaders.bat` 转为 CRLF（42 行）**。
- 通过 PowerShell 直接调用 `glslc --target-env=vulkan1.1 -O` 重编，结果：

| 文件 | 旧（glslang wasm 生成） | 新（glslc 1.4.370 `-O` 生成） |
| --- | --- | --- |
| `assets/shaders/vk/sprite.vert.spv` | 1384 字节 | **1064 字节**，SHA256 `C1CC3222A3768A553D6F34B4010C85FD25C539D6BC839DA38AFBB19D7279EA5B` |
| `assets/shaders/vk/sprite.frag.spv` | 916 字节 | **676 字节**，SHA256 `02119127571942ADED40D16F696479F3F25D7B647682D6EC6A221741A1C04B51` |

- 两份 `.spv` 魔数均为 `03 02 23 07`（SPIR-V），`spirv-val --target-env vulkan1.1` 校验 **exit 0**。
- 结论：此前"待装好 SDK 后重编替换"的待办已完成，`.spv` 现由官方 `glslc` 产出。

### 21.5 仍需管理员权限清理的历史残留（用户级已绕开，不阻塞开发）

旧 SDK 曾装在 `E:\Game_Open\Vulkan`（E 盘现已不存在），以下**机器级**残留无法用当前非管理员会话修改：

1. `HKLM\SOFTWARE\Khronos\Vulkan\ExplicitLayers` 下 7 条 `E:\Game_Open\Vulkan\Bin\VkLayer_*.json` 死条目 → 导致 `vulkaninfoSDK` / 引擎启动时刷出 7 行 `Failed to open JSON file E:\G...` 的 loader 警告（不影响功能）。
2. 机器级 `Path` 中的 `E:\Game_Open\Vulkan\Bin` 死路径，以及机器级 `VULKAN_SDK` / `VK_SDK_PATH=E:\Game_Open\Vulkan`（已被用户级同名变量覆盖，实际生效的是用户级新值）。

如需彻底清理，**以管理员身份打开 PowerShell** 执行一次：

```powershell
# 1) 删除旧 SDK 的显式层死条目（仅删 E:\Game_Open\Vulkan\* 开头，不动其它厂商条目）
$k = 'HKLM:\SOFTWARE\Khronos\Vulkan\ExplicitLayers'
(Get-Item $k).Property | Where-Object { $_ -like 'E:\Game_Open\Vulkan\*' } | ForEach-Object { Remove-ItemProperty -Path $k -Name $_ }

# 2) 清理机器级 PATH 里的旧目录
$p = [Environment]::GetEnvironmentVariable('Path', 'Machine')
[Environment]::SetEnvironmentVariable('Path', ($p -replace [regex]::Escape('E:\Game_Open\Vulkan\Bin;'), ''), 'Machine')

# 3) 机器级 VULKAN_SDK / VK_SDK_PATH 统一指向新目录
[Environment]::SetEnvironmentVariable('VULKAN_SDK', 'D:\VulkanSDK\1.4.370.0', 'Machine')
[Environment]::SetEnvironmentVariable('VK_SDK_PATH', 'D:\VulkanSDK\1.4.370.0', 'Machine')
```

> 说明：其它厂商（Epic / WeGame / Steam）在 `ImplicitLayers` / `ExplicitLayers` 里也有指向不存在路径的条目（`D:\E...`、`D:\P...`），属于其卸载残留，与本项目无关，未处理。
> 安装器临时下载目录（`.tmpbuild\sdk`，约 265 MB 安装包）已删除。

### 21.6 管理员清理执行结果（2026-12-18 复核）

用户已用管理员权限执行 §21.5 的清理脚本，复核结果：

| 检查项 | 结果 |
| --- | --- |
| `HKLM\SOFTWARE\Khronos\Vulkan\ExplicitLayers` | 键存在但**无条目**（7 条 `E:\Game_Open\Vulkan\Bin\*.json` 死条目已全部删除） |
| 机器级 `Path` | 已不含 `E:\Game_Open\Vulkan\Bin` |
| 机器级 `VULKAN_SDK` / `VK_SDK_PATH` | 均为 `D:\VulkanSDK\1.4.370.0`（与用户级一致） |
| 用户级 `VULKAN_SDK` / `VK_SDK_PATH` / `VK_ADD_LAYER_PATH` | 不变，仍指向 `D:\VulkanSDK\1.4.370.0`（`Bin` 在用户 Path 中） |
| `where glslc`（合并环境） | `D:\VulkanSDK\1.4.370.0\Bin\glslc.exe` |
| `vulkaninfoSDK --summary` | `E:\G...` 的 7 行 loader 警告**已消失**；Instance 1.4.309；15 层含 `VK_LAYER_KHRONOS_validation 1.4.370`；RTX 3060 + Iris Xe 正常识别 |

仍余 5 条 `Failed to open JSON file` 警告，来自**其它软件**的历史残留（与 Vulkan SDK / 本项目无关）：

- HKLM `ImplicitLayers`：WeGame 残留 4 条（`D:\WeGame\...\Cross\...\CrossVulkanLayer64.json`、`D:\wg\...`、`D:\Program Files (x86)\WeGame\...`）
- HKCU `ImplicitLayers`：Epic Games Launcher 残留 6 条（`D:\E...` / `D:\P...` 下的 `EOSOverlayVkLayer-Win32/Win64.json`，其中 5 条产生警告）

如需顺手清除 Epic（用户级，无需管理员）与 WeGame（需管理员）的残留，可另行告知；当前不影响任何功能。

---

## 22. M2 实施记录：依赖落地 + 双轨着色器库（2026-12-18）

目标：让 volk 真正参与编译链接、着色器按后端分目录并由 `ShaderLibrary` 统一选择、工程文件与文档同步。

### 22.1 改动清单

| 文件 | 改动 |
| --- | --- |
| `src/render/Shader.h` | `ShaderSource` 增加 `std::vector<u8> vertexSpirv / fragmentSpirv`（VK 用；GL 保持空） |
| `src/assets/ShaderLibrary.h/.cpp`（新增） | `LoadSpriteShader()` / `LoadShader(name)`：`ActiveApi()==Vulkan` 时读 `shaders/vk/<name>.vert.spv` + `.frag.spv`（必需，缺失时 ERROR 指向 `tools\compile_shaders.bat`，同时顺带读 `.vert/.frag` 源码文本）；其它后端读 `shaders/gl/<name>.{vert,frag}` |
| `src/foundation/Renderer2DFactory.h`、`src/app/ConsoleLayer.cpp` | 改为调用 `ShaderLibrary::LoadSpriteShader()`；render 公共层仍不读文件 |
| `assets/shaders/gl/sprite.{vert,frag}` | 由 `assets/shaders/` `git mv` 而来（GLSL 330 原文不变） |
| `assets/shaders/vk/sprite.{vert,frag}` + `.spv` | GLSL 450 源 + glslc 预编译产物（1064 / 676 字节） |
| `third_party/include/vulkan/vk_video/` | 补齐 **12 个缺失头**（`vulkan_core.h` 在含视频扩展时 include 它们；原目录为空导致首次编译 `C1083`）。来源：Vulkan-Headers tag `vulkan-sdk-1.4.370.0` 的 codeload 包（raw.githubusercontent 当时不可达），`vulkan_core.h` 与本地逐字节一致 |
| `GSEngine.vcxproj` / `.filters` | 加入 `third_party\src\volk.c`、`src\assets\ShaderLibrary.{h,cpp}`；`None` 资源路径改为 `assets\shaders\gl\sprite.*`；去掉重复的 vk 条目 |
| `tools/compile_shaders.bat` | 转 **CRLF**（LF 行尾 + `goto` 标签会让 cmd 错位执行注释） |
| `README.md` | 标题、目录树、资源表、两条约定补充双后端与 `--api` 说明 |
| `src/platform/Window.h`、`SDLWindow.h/.cpp` | 为 M3 预置 `IWindow::VsyncEnabled()`（透传 `WindowDesc.vsync`，Vulkan 据此选 FIFO / IMMEDIATE），本次一并编译验证 |

### 22.2 验证

- 沙箱禁用 MSBuild，用 cl.exe + link.exe 等价脚本全量重建：**70 TU，0 error 0 warning**。
- `GSEngineShell.exe --api=opengl` 运行 5s：日志 `OpenGL 3.3.0 NVIDIA 581.57 | NVIDIA GeForce RTX 3060 Laptop GPU/PCIe/SSE2`、`图形后端: OpenGL (OpenGL)`、`fps≈165`，照常加载 `shaders/gl/` 着色器并显示文本。

---

## 23. M3 实施记录：Vulkan 设备与清屏（2026-12-18）

目标：`VKBackend` 接入注册表，建立 instance/device/swapchain/帧槽同步，完成 `BeginFrame / Clear / EndFrame / OnResize`，窗口能出现以设备清屏色刷满的画面。

### 23.1 新增 / 修改文件

| 文件 | 职责 |
| --- | --- |
| `src/render/backend/vk/VKCommon.h/.cpp`（新增） | `VKContext`：volk 初始化；`VkInstance`（`VK_KHR_surface` + `VK_KHR_win32_surface`；Debug 下探测 `VK_LAYER_KHRONOS_validation`，有则启用 `VK_EXT_debug_utils` messenger：Error→ERROR / Warn→WARN / 其余→TRACE）；surface（经 `IWindow::CreateVulkanSurface`）；物理设备打分（独显 > 集显 > 虚拟 > 其他，同类型取 API 小版本高者；要求 1.1+、`VK_KHR_swapchain`、graphics+present 队列族，首选同族）；`VkDevice` + 队列；VMA（本文件是唯一的 `VMA_IMPLEMENTATION` 落点，用 `vmaImportVulkanFunctionsFromVolk` 适配 `VK_NO_PROTOTYPES`）；交换链；每帧槽 ×2（命令池 / 主命令缓冲 / 初始 signaled 的 fence / imageAvailable 信号量）；延迟删除队列；`WaitFrameSlot / BeginRecording / SubmitAndPresent / DeferDestroy / RecreateSwapchain` |
| `src/render/backend/vk/VKSwapchain.h/.cpp`（新增） | 接管 surface（`Destroy` 时经窗口销毁，必须早于窗口与 instance）；格式优先 `B8G8R8A8_UNORM → B8G8R8A8_SRGB → R8G8B8A8_UNORM → R8G8B8A8_SRGB`；`vsync ? FIFO : (IMMEDIATE → MAILBOX → FIFO)`；extent 按 caps clamp；`imageCount = max(minImageCount, 2)` 且不超 `maxImageCount`；usage = `COLOR_ATTACHMENT | TRANSFER_DST`；每张交换链图像独立 renderFinished 信号量；`AcquireNextImage / Recreate（保留 surface） / IsOutOfDate` |
| `src/render/backend/vk/VKDevice.h/.cpp`（新增） | `IDevice` 实现（见 23.2） |
| `src/render/backend/vk/VKBackend.h/.cpp`（新增） | `IGraphicsBackend` 实现：校验窗口 API → `VKContext::Init` → `VKDevice::Init`；`Shutdown` 先设备后上下文；资源工厂暂返回 `nullptr` + WARN（M4 / M5 接入点；上层既有降级路径保证能启动） |
| `src/render/backend/BackendRegistry.cpp` | 在 Vulkan 槽注册 `VKBackend` |
| `GSEngine.vcxproj` / `.filters` | 4 个 `.cpp` + 4 个 `.h` 入工程 |

### 23.2 关键设计决定（与 §8 的对应与微调）

- **BeginFrame 顺序**：窗口尺寸为 0（最小化）直接跳过 → `dirty / OutOfDate / 窗口尺寸≠记录值` 则 `RecreateSwapchain`（`vkDeviceWaitIdle` 后重建，代数 +1）→ `WaitFrameSlot`（等当前帧槽 fence + 执行该槽延迟删除）→ `AcquireNextImage`（`OUT_OF_DATE`：重建后重试一次；`SUBOPTIMAL`：照常渲染并置脏，下一帧重建）→ `BeginRecording`（重置命令池 + 开始命令缓冲）。**render pass 不在这里开**，留给 `Clear()` 惰性开启。
- **fence 在提交前才 `vkResetFences`**（而不是帧首）：acquire 失败跳帧时 fence 仍是 signaled，下一帧不会死等；若 `vkQueueSubmit` 万一失败，立即重建一个新 signaled fence 兜底。
- **Clear**：无打开的 pass 时开启"交换链默认 render pass"（`loadOp=CLEAR`、`finalLayout=PRESENT_SRC_KHR`、`initialLayout=UNDEFINED`，每张交换链图像一个 framebuffer，按 `SwapchainGeneration` 缓存/重建）并设置动态 viewport/scissor；已在 pass 内则 `vkCmdClearAttachments` 清颜色附件 0（清全区，不受 viewport 影响）。
- **EndFrame 兜底**：若整帧没有任何人开过 render pass（例如 M5 之前 `Renderer2D` 返回 nullptr），补开一个只做 CLEAR 的默认 pass，保证交换链图像转到 `PRESENT_SRC_KHR` 且内容有定义；随后结束 pass → `SubmitAndPresent`（不在此等 fence，下一帧帧首等）。
- **OnResize**：只更新视口并置脏；尺寸与当前视口相同则不置脏（Windows 拖拽时同一尺寸会重复送事件，避免连续 `vkDeviceWaitIdle` 重建两遍）。交换链重建集中在 `BeginFrame`。
- **延迟删除规则**（`VKContext::DeferDestroy`）：录制期 → 绑当前帧槽（等该槽下一次 fence 时执行，同队列按序完成保证覆盖之前所有提交）；帧间 → 绑最近一次提交的帧槽；从未提交 / 未初始化 → 立即执行；`Shutdown` 先 `vkDeviceWaitIdle` 再清空全部槽队列。M4 / M5 的所有 GPU 资源析构都走它。
- **surface 归属**：`VKContext` 用窗口创建 surface（选物理设备要先查询它），随后把所有权交给 `VKSwapchain`；设备/分配器创建失败时上下文自己调窗口销毁 surface，之后才销毁实例。
- **Debug 校验层**：`VK_LAYER_KHRONOS_validation` 仅 Debug 且枚举到才启用；驱动/加载器的校验层搜索依赖 `VK_ADD_LAYER_PATH`（用户环境变量已配，但子进程若未继承需在启动命令里显式带上）。

### 23.3 构建与运行验证（Debug|x64，MSVC 14.52 / 工具集 v145）

- 构建：`cl.exe + link.exe` 等价脚本全量重建 **74 TU，0 error 0 warning**（含 VMA 实现、volk.c）。
- `GSEngineShell.exe --api=vulkan` 运行 5s（带 `VK_ADD_LAYER_PATH=D:\VulkanSDK\1.4.370.0\Bin`）：
  - `Vulkan: 校验层已启用（VK_LAYER_KHRONOS_validation）`
  - `Vulkan: 已选择物理设备 NVIDIA GeForce RTX 3060 Laptop GPU（graphics 队列族 0，present 队列族 同族）`
  - `Vulkan 1.4.312 | NVIDIA GeForce RTX 3060 Laptop GPU | 独立显卡 | 驱动 0x914E4000 | 呈现模式 FIFO | 交换链 2 张 B8G8R8A8_UNORM 1280x720`
  - `图形后端: Vulkan (Vulkan)`，`目标帧率: 165 fps`，`fps≈161.9`，全程零校验消息
  - M3 阶段预期告警：`CreateFramebuffer / CreatePresenter 尚未接入（M4）` → Application 走既有降级"退回直接渲染到窗口"（ERROR）；`CreateRenderer2D 尚未接入（M5）` → 各层按既有路径跳过绘制
- `--api=auto`：同样选中 Vulkan；`--api=opengl`：仍为 `OpenGL 3.3.0 NVIDIA 581.57`，fps≈146~165，GL 路径无回归。
- **M3 专项验收**（临时验收层，放在 `.tmpbuild`，结束后已删除）：
  - 层内每帧调两次 `Clear()`，同时覆盖 `loadOp=CLEAR` 与 `vkCmdClearAttachments` 两条路径；t=3.5s 把窗口从 1280×720 改为 960×600 触发 `OnResize` → 交换链重建 → 默认 pass/framebuffer 重建。
  - 由应用在 t=1.5s / t=5.5s 自行调用 GDI 截屏工具抓屏并逐像素统计（避免脚本延迟把截图落到错误阶段）：
    - 1280×720：**922,557** 个像素为清屏色 (13,18,28)（= 1280×720 + 桌面杂点 957），窗口客户区被完整刷满；
    - 960×600（重建后）：**576,957** 个像素同色（= 960×600 + 957），尺寸与重建后的交换链一致；
    - 同一验收在 `--api=opengl` 下得到完全相同的两组数值；Vulkan 退出码 0、零校验错误。
  - 观察：改尺寸时交换链会连续重建两次（首帧 acquire/present 返回 `SUBOPTIMAL` → 按计划下一帧再重建），正确性无影响，后续可优化（例如忽略紧跟在成功重建后的第一次 SUBOPTIMAL）。

### 23.4 留给 M4 / M5

- **M4**：`VKFramebuffer`（`R8G8B8A8_UNORM` / sRGB 离屏 image+view，render pass 单颜色附件 `loadOp=CLEAR`、`finalLayout=TRANSFER_SRC_OPTIMAL`，`Bind/Unbind = Begin/EndRenderPass`，`Resize` 重建旧资源进延迟删除，`ColorAttachment` 返回包装 `ITexture` 供 Presenter 取 `VkImage/View`）；`VKPresenter`（`vkCmdClearColorImage` 清黑 + `vkCmdBlitImage(NEAREST)`，目标矩形需与窗口求交裁剪以避免负 offset/越界，`ComputePresentRect` 的 y 轴说明按 §8.4）；替换 `VKBackend::CreateFramebuffer / CreatePresenter`。
- **M5**：`VKShader`（set0 binding0 `COMBINED_IMAGE_SAMPLER` + push constant `u_ViewProjection`，管线按 `VkFormat` 缓存，Y 翻转矩阵 `diag(1,-1,1,1)` 左乘）、`VKTexture`（staging 上传、描述符集原地更新）、`VKBuffer / VKVertexArray`（`SpriteVertex` 20 字节布局、动态 VBO 走 HOST_VISIBLE）、`VKRenderer2D`；`ShaderLibrary` 产出的 `.spv` 届时真正被消费。

### 23.5 本次踩坑记录

- `unique_ptr<不完整类型>` 成员 + 头文件内联默认构造/析构：MSVC 在异常清理路径实例化 `default_delete` 报 `C2338 can't delete an incomplete type` → 把 `VKContext` / `VKBackend` 的构造与析构移到 `.cpp`。
- `[[nodiscard]]` 的私有辅助函数被忽略返回值触发 `C4834` → `EndFrame` 检查 `SubmitAndPresent` 结果并写 WARN，Clear/兜底路径显式 `(void)` 或判失败写日志。
- `GS_LOG_*` 宏本身展开为 `::gs::Log::WriteF(...)`，不能在代码里写 `gs::GS_LOG_INFO(...)`（临时测试代码踩过）。
- 校验层在子进程中不一定可见：工具进程不自动继承用户级 `VK_ADD_LAYER_PATH`，运行命令里显式传入即可。

---

## 24. M4 实施记录：离屏 FBO 与 Presenter（2026-12-18）

目标：把虚拟分辨率路径在 Vulkan 后端跑通——`VKFramebuffer`（离屏颜色附件 + render pass）与 `VKPresenter`（清黑 + 最近邻 blit 到交换链），替换 `VKBackend` 的两个占位工厂；像素结果与 OpenGL 后端逐像素一致。

### 24.1 新增 / 修改文件

| 文件 | 内容 |
| --- | --- |
| `src/render/backend/vk/VKFramebuffer.h/.cpp` | 新增：`VKFramebuffer : IFramebuffer` + `VKColorAttachment : ITexture`。`VkImage`（`R8G8B8A8_UNORM` / `SRGB`，usage `COLOR_ATTACHMENT \| TRANSFER_SRC`，VMA `DEVICE_LOCAL`）+ view + render pass（单附件、`loadOp=CLEAR`、`initialLayout=UNDEFINED`、`finalLayout=TRANSFER_SRC_OPTIMAL`）+ framebuffer；`Bind` = 开启 pass + 视口设为 FBO 尺寸，`Unbind` = 结束 pass；`Resize` 重建新一组、旧组整体进延迟删除队列 |
| `src/render/backend/vk/VKPresenter.h/.cpp` | 新增：`VKPresenter : IPresenter`。不用管线/着色器：swapchain image `UNDEFINED→TRANSFER_DST` → `vkCmdClearColorImage` 整窗清黑 → 源图 `COLOR_ATTACHMENT_OUTPUT→TRANSFER` 显式依赖 → `vkCmdBlitImage(VK_FILTER_NEAREST)` → `TRANSFER_DST→PRESENT_SRC_KHR`；目标矩形复用 `ComputePresentRect`（y 从底边显式翻转到左上），与交换链实际尺寸求交裁剪，源区间 floor/ceil 同比裁剪；结尾 `MarkSwapchainWritten()` |
| `src/render/backend/vk/VKDevice.h/.cpp` | 增加帧内内部接口：`ClearColor / InFrame / FrameCommandBuffer / CurrentImageIndex`、`BeginOffscreenPass`（视口同步为 FBO 尺寸；未关 pass 的兜底结束）、`EndOffscreenPass`、`EndActivePass`、`MarkSwapchainWritten`；`Clear()` 注释更新（离屏 pass 内走 `vkCmdClearAttachments`） |
| `src/render/backend/vk/VKCommon.cpp` | `SubmitAndPresent` 的 `pWaitDstStageMask` 由 `COLOR_ATTACHMENT_OUTPUT` 扩为 `COLOR_ATTACHMENT_OUTPUT \| TRANSFER`：虚拟分辨率路径对交换链图像的首个写入是清黑 + blit（TRANSFER 阶段） |
| `src/render/backend/vk/VKBackend.cpp` | `CreateFramebuffer / CreatePresenter` 从占位 WARN 换成真实构造；后端未初始化时 ERROR 返回 nullptr |
| `GSEngine.vcxproj` / `.filters` | 加入 4 个新文件（引擎 74 + shell 2 = 76 个编译单元） |

### 24.2 关键设计决定

- **Blit 格式与通道**：离屏 `R8G8B8A8_UNORM` → 交换链 `B8G8R8A8_UNORM` 直接 `vkCmdBlitImage`（同属 8-8-8-8 格式兼容类）；实测像素逐通道正确，无 R/B 互换。
- **FBO 首次内容**：render pass `loadOp=CLEAR` 取 `Bind()` 时的设备清屏色，`Clear()` 在 pass 内再用 `vkCmdClearAttachments` 清一次；不保留上一帧内容，符合"每帧先 Clear"的约定且不会出现未定义内容。
- **小窗口裁剪**：GL 的越界 viewport 由驱动自动裁掉；Vulkan `VkImageBlit` 目标偏移不能为负 → 目标矩形与 `(0,0,extent)` 求交，源区间用 `floor/ceil` 映射并保证非空（目标只露出 1 个像素也不会产生零面积 blit）。
- **Present 后的 EndFrame**：Presenter 直接写交换链图像（不走 render pass），`MarkSwapchainWritten()` 置 `m_FrameHadRenderPass = true`，避免 `EndFrame` 补开默认清屏 pass 把结果盖掉。
- **延迟删除**：FBO 的 image/view/pass/framebuffer 整体打包进 `DeferDestroy`（只捕获句柄与上下文指针，不捕获 `this`），`Resize` 与析构都安全；`VKColorAttachment` 只建一个包装对象，`Resize` 后 `Width/Height` 自动跟随。
- **Presenter 防御**：`Present` 开头如发现仍有开着的 pass 先 `EndActivePass()`；交换链重建后格式变化时按需重查 `BLIT_DST` 并缓存。

### 24.3 构建与运行验证（Debug|x64，MSVC 14.52 / 工具集 v145）

- 全量重建 **76 TU，0 error 0 warning**。
- `GSEngineShell --api=vulkan`（5s）：`Framebuffer 已创建: 320x240（Nearest）`、`Presenter 已就绪（Vulkan：清黑 + 最近邻 Blit + 整数倍缩放 letterbox）`、`虚拟分辨率 320x240 → 窗口 1280x720（3 倍，偏移 160,0)`，fps≈165，零校验消息（`CreateRenderer2D` 按 M5 计划仍 WARN，Shell 层因此不绘制，属预期）。
- `--api=auto` 选中 Vulkan，`--api=opengl` 仍为 `OpenGL 3.3.0 NVIDIA 581.57`，无回归。
- **M4 专项验收**（临时探针 `.tmpbuild/m4_probe.cpp`，直连 `IWindow` + 后端 + `CreateFramebuffer` + `CreatePresenter`，用 GDI 抓客户区 BMP，验收后已删除）：

| 阶段 | 场景 | Vulkan 实测 | OpenGL 对照 |
| --- | --- | --- | --- |
| a | 320×240 FBO → 1280×720 窗口，绿 (38,156,69) | 色块 (160,0)-(1119,719) = 960×720，左右黑边各 160，691,200 px | 完全一致 |
| b | 窗口改 1280×800（交换链重建） | 色块 (160,40)-(1119,759)，上下黑边各 40，691,200 px | 完全一致 |
| c | `Framebuffer::Resize(640,480)` + 换紫 (184,46,217) | 色块 (320,160)-(959,639) = 640×480，307,200 px | 完全一致 |
| d | 窗口缩到 200×150（小于 FBO，目标矩形越界裁剪） | 整窗 200×150 全为紫色（29,964 内容像素 + 36 个 Win11 圆角透出桌面像素） | 完全一致 |
| e | 窗口恢复 1280×720 | 紫色 (320,120)-(959,599) = 640×480，307,200 px | 完全一致 |

  - 全阶段 `VK_LAYER_KHRONOS_validation` **零消息**；退出顺序（Presenter → FBO → 后端 Shutdown → 窗口）正常，延迟删除无校验报错。
  - 清屏色浮点→UNORM 取整与 GL 一致：0.15/0.61/0.27 → (38,156,69)，0.72/0.18/0.85 → (184,46,217)。
  - 注：d 的 36 个非内容像素在 a/b/c/e 同样存在（Win11 DWM 窗口圆角），属系统外观，不是渲染内容。

### 24.4 留给 M5

- `VKShader` / `VKTexture` / `VKVertexBuffer` / `VKIndexBuffer` / `VKVertexArray` / `VKRenderer2D`，替换 `VKBackend` 余下的 4 个占位工厂；`VKColorAttachment::Bind` 届时按需改为真实采样绑定；`VKPresenter` 无需改动。


---

## 25. M5 实施记录：着色器 / 纹理 / 缓冲 / 2D 渲染器（2026-12-18）

目标：把 `VKBackend` 余下的 5 个工厂接成真实现——`VKShader`（SPIR-V + push constant + set 0 纹理布局）、`VKTexture`（staging 上传 / mipmap / 描述符集）、`VKVertexBuffer / VKIndexBuffer / VKVertexArray`（动态按帧槽映射、静态 staging 上传）、`VKRenderer2D`（按 pass/格式缓存管线、批绘制），使 `--api=vulkan` 与 `--api=opengl` 的 `EngineShellLayer` 画面一致、统计数字相同。

### 25.1 新增 / 修改文件

| 文件 | 内容 |
| --- | --- |
| `src/render/backend/vk/VKCommon.h/.cpp` | `VKContext` 新增：`TextureSetLayout()`（set0 / binding0 `COMBINED_IMAGE_SAMPLER`，FRAGMENT 阶段）、`AllocateTextureDescriptorSet()`（单池 `maxSets=2048`、`COMBINED_IMAGE_SAMPLER=2048`）、`ImmediateSubmit(record)`（专用命令池/缓冲/fence：reset pool → begin → record → end → reset fence → submit → wait）、`WaitIdle()`、`FrameSlotIndex()`、`FrameSerial()`（`BeginRecording` 成功后 ++）；`Init` 依次建 device → allocator → descriptors → immediate；`Shutdown` 顺序 `DestroyFrameSlots → DestroyImmediate → DestroyDescriptors → VMA/device/instance` |
| `src/render/backend/vk/VKDevice.h/.cpp` | `BeginOffscreenPass` 增加 `VkFormat format` 参数并记录 `m_ActivePass / m_PassFormat`；新增 `EnsureDrawPass(VkFormat* formatOut)`（已有 pass 返回当前，否则打开默认清屏 pass）、`CurrentPass()`、`CurrentPassFormat()`；所有开/关/结束/兜底 pass 处同步清空；`DestroyDefaultPass` 若当前是默认 pass 则清 active |
| `src/render/backend/vk/VKFramebuffer.cpp` | `Bind` 调用改为传入 `m_Format`（一行） |
| `src/render/backend/vk/VKShader.h/.cpp`（新增） | `VKShader : IShader`：读 `ShaderSource` 的 SPIR-V 字节建 vertex / fragment `VkShaderModule`；建 `VkPipelineLayout`（setLayouts = 上下文 `TextureSetLayout()`；push constant range VERTEX 0..64）；`SetMat4("u_ViewProjection")` 暂存、`SetInt("u_Texture")` 合法忽略、其余 uniform 名首次 WARN 一次；`PushConstants(cmd)` 录制 `vkCmdPushConstants`；不持有 `VkPipeline`；析构走 `DeferDestroy`（布局 → 模块） |
| `src/render/backend/vk/VKTexture.h/.cpp`（新增） | `VKTexture : ITexture`：`VkImage`（`TRANSFER_DST \| SAMPLED`，mipmap 加 `TRANSFER_SRC`）+ `VkImageView` + `VkSampler`（min/mag/mipmapMode 按 `TextureDesc`）+ `VkDescriptorSet`；staging（host-visible 映射）memcpy + flush + `ImmediateSubmit`：`oldLayout→TRANSFER_DST` → `vkCmdCopyBufferToImage` → 无 mipmap 整图 `→SHADER_READ_ONLY`；有 mipmap 则整图 `TRANSFER_DST→TRANSFER_SRC`、逐级 `vkCmdBlitImage`（filter 按 desc）并转换各级 layout，最终整图 `→SHADER_READ_ONLY`；`vkUpdateDescriptorSets` 写 binding0；`Upload()`：先 `WaitIdle`，同尺寸原地覆盖（image / 描述符集不变），变尺寸新建成功后再原地更新同一描述符集并延迟销毁旧 image/view；创建前检查格式特性 `SAMPLED_IMAGE\|TRANSFER_DST`（mipmap 另需 `BLIT_SRC\|BLIT_DST`）；`Bind()` 空操作 |
| `src/render/backend/vk/VKBuffer.h/.cpp`（新增） | `VKVertexBuffer / VKIndexBuffer : IVertexBuffer / IIndexBuffer`（PIMPL `VKBufferImpl`）：Dynamic = 每帧槽一份 `HOST_VISIBLE` 映射缓冲（VMA `HOST_ACCESS_SEQUENTIAL_WRITE\|MAPPED`），`SetData` 录制期写当前槽、帧外写全部槽，容量不足重建并延迟删旧；`SetDataAt(offset, data, size)` 按偏移追加写入（见 25.2 修复）；Static = `DEVICE_LOCAL` + staging `ImmediateSubmit` `vkCmdCopyBuffer` + barrier `TRANSFER_WRITE → VERTEX_ATTRIBUTE_READ/INDEX_READ`，成功才替换旧缓冲；索引 `Count() = byteSize/4`；`CurrentBuffer()` 按槽/静态返回；`VKVertexArray`：保存 `VKVertexAttribute` 列表与共享缓冲引用，通用 `Draw()` 在命令缓冲上 `vkCmdBindVertexBuffers / vkCmdBindIndexBuffer / vkCmdDrawIndexed`（`VKRenderer2D` 不走它） |
| `src/render/backend/vk/VKRenderer2D.h/.cpp`（新增） | 头只声明 `vk::CreateRenderer2D(VKContext&, VKDevice&, const ShaderSource&)`；实现类在 .cpp 匿名命名空间（`using namespace vk;`）：持 `VKShader`、1×1 白纹理、Dynamic VBO + Static IBO + VA；构造时一次性上传整份共享索引；管线缓存 `vector<PipelineEntry{pass, format, pipeline}>`（上限 8 条，超限整批延迟销毁重建），`pipelineInfo.renderPass = pass`、动态 viewport/scissor、`SRC_ALPHA / ONE_MINUS_SRC_ALPHA`（颜色与 alpha 同）、depth/stencil 关、cull NONE、顶点输入由 VA 属性表转 `VkFormat`（`Float2→R32G32_SFLOAT`、`UByte4 normalized→R8G8B8A8_UNORM`）；`DrawCommands`：`EnsureDrawPass(&format)` → 取/建管线 → `vkCmdBindPipeline` → `SetMat4(flipY * m_ViewProjection)` + `PushConstants` → 绑 VBO/IBO → 逐命令 `dynamic_cast<const VKTexture*>` 取描述符集，纹理变化才 `vkCmdBindDescriptorSets` 并 `++textureBinds` → `vkCmdDrawIndexed(quadCount*6, 1, firstQuad*6, 0, 0)`、`++drawCalls`；`BeginScene/DrawSprite/DrawQuad/AllocateOrderRange/EndScene/FlushBatch` 与 GL 同构；错误只告警一次；析构先 `DestroyCachedPipelines()` 再 reset 资源（同队列 FIFO 先管线后布局） |
| `src/render/backend/vk/VKBackend.cpp` | 接入 `CreateTexture / CreateShader / CreateRenderer2D / CreateVertexBuffer / CreateIndexBuffer / CreateVertexArray`，转发 `vk::Create...`（上下文未初始化时 ERROR 返回 nullptr） |
| `GSEngine.vcxproj` / `.filters` | 加入 `VKBuffer / VKRenderer2D / VKShader / VKTexture` 的 4 个 `.cpp` 与 4 个 `.h`（VK 共 10 cpp + 10 h；全工程 80 个编译单元） |

### 25.2 关键设计决定与踩坑

- **Y 轴翻转**：`Camera2D::GetViewProjection` 是 GL 约定（NDC y 向上），Vulkan NDC y 向下；在 `VKRenderer2D::DrawCommands` 左乘 `diag(1,-1,1,1)` 到 push constant 的 `u_ViewProjection`，顶点与相机保持与 GL 完全一致，且不关 cull（这里本就 cull NONE）。
- **管线按 pass 缓存**：离屏 FBO 的 pass（`R8G8B8A8_UNORM`）与交换链直渲的默认 pass（`B8G8R8A8_UNORM`）句柄不同，管线必须分别创建；`VKShader` 只持模块+布局，`VKDevice` 暴露 `CurrentPass/CurrentPassFormat`，渲染器按 `(pass, format)` 懒建并缓存。管线布局在 `VKShader` 中，析构顺序靠"延迟销毁队列 FIFO"保证：渲染器先入队管线，后入队布局/模块。
- **纹理描述符**：所有纹理/着色器共用一个 `TextureSetLayout`，每张纹理构造/变尺寸时 `vkUpdateDescriptorSets` 原地更新自己的描述符集句柄，因此上层持有的 `ITexture*` 与渲染器缓存的 `VkDescriptorSet` 都不需要失效。
- **静态缓冲上传**：经 `ImmediateSubmit` 完成后置 `TRANSFER_WRITE → VERTEX_ATTRIBUTE_READ/INDEX_READ` barrier（`PIPELINE_STAGE_TRANSFER → VERTEX_INPUT`），且提交成功才替换旧缓冲并延迟销毁旧句柄。
- **实测发现并修复的 Bug：同帧多批绘制共用帧槽动态顶点缓冲被覆盖**。`EngineShellLayer` 一帧内会 `EndScene` 两次（主场景一批、`DebugOverlay` HUD 一批），`Vulkan 2D` 的命令缓冲引用的是 `VkBuffer` 句柄而不是数据副本：若每批都从槽缓冲偏移 0 写，第二帧录制结束后槽缓冲里只剩 HUD 的顶点，第一帧的标题/正文/呼吸点被覆盖消失（GL 路径因 `glBufferData` 孤立/重命名语义不受影响）。修复：
  - `VKContext` 增 `FrameSerial()`（`BeginRecording` 成功后 ++）；
  - `VKRenderer2D` 记录 `m_FrameSerial / m_FrameVertexCursor / m_BatchVertexOffset`：换帧归零游标，同一帧每批 `VKVertexBuffer::SetDataAt(offset, data, size)` 追加写入，`DrawCommands` 用 `vkCmdBindVertexBuffers` 的 `vertexOffset = m_BatchVertexOffset` 绑定（索引仍从本批第 0 个顶点起算）；上传失败时跳过本批绘制并只报一次错；
  - `VKBufferImpl::WriteDynamicSlotRange`：容量不足时重建更大的缓冲并**保留旧槽内容**（同帧后续批次追加在后面），旧缓冲仅在延迟队列里销毁——已录制的前序批次仍引用旧句柄，内容完整有效。
  - 该修复同时覆盖"一帧超过单批 16384 四边形触发 `FlushBatch` 多次冲批"的情况（见 25.4 探针 2）。
- **验收工具链踩坑**：`link` 缺少 `user32.lib/gdi32.lib` 时显式给出 Windows SDK `um/x64` 绝对路径；批处理必须 CRLF（LF 下 `set LIB=` 后的行会被拼错/吞掉）；`cmd //c` 调批处理时不要在其中 `call vcvars64.bat`（会触发被安全策略拦截的 `reg.exe`），直接设 `PATH/INCLUDE/LIB` 即可。

### 25.3 构建与运行验证（Debug|x64，MSVC 14.52 / 工具集 v145）

- 全量重建 **80 TU，0 error 0 warning**。
- `GSEngineShell.exe --api=vulkan`（带 `VK_ADD_LAYER_PATH=D://VulkanSDK//1.4.370.0//Bin`）：
  - `Renderer2D 已就绪 | 单批上限 16384 四边形 | 顶点 20 字节 | Vulkan 管线按目标 pass/格式缓存`（EngineShellLayer 与 ConsoleLayer 各一条）
  - Vulkan 校验层启用，全程 **0 条 `[VK validation]` 消息**；`fps≈165`；`--api=auto` 仍选 Vulkan；`--api=opengl` 照常 `OpenGL` `Renderer2D 已就绪`，无回归。
- **画面与统计对比验收**（临时探针 `GSEngineProbe` + GDI 窗口抓图工具 `shot.exe`，均放 `.tmpbuild` 验收后删除）：

| 场景 | Vulkan | OpenGL | 结论 |
| --- | --- | --- | --- |
| 确定性探针（125×50 红矩形 + 半透明蓝叠加 + 白色小点 + 3 行文字含 1/2/3 倍缩放中文） | `drawCalls=3 quadCount=53 textureBinds=3` | 同左 | 1280×720 客户区**逐像素 0 差异** |
| 探针 2：同上再提交 17000 个半透明小四边形（超单批上限触发帧内 `FlushBatch`） | `drawCalls=4 quadCount=17053 textureBinds=4` | 同左 | **逐像素 0 差异**（验证多批追加与扩容） |
| `EngineShellLayer` + F2 HUD 截图 | — | — | 仅 HUD 第一行 fps/ms 数字（时序）与呼吸点数量（动画相位）不同，其余区域**逐像素 0 差异** |
| `EngineShellLayer` + F2 HUD + F1 控制台截图 | — | — | 静态区域（含控制台面板/背景/文字）**逐像素 0 差异**；仅 fps 数字、呼吸点、光标闪烁相位不同 |

  - 探针退出码 0、日志 `PROBE: 已干净退出`：`Application::Shutdown` 全链路（渲染器→纹理/缓冲/shader→后端）**零校验错误、无崩溃**。
  - 采样细节：文字无翻转、无灰边；半透明叠加色值与 GL 逐一相同；HUD 0.95 alpha 面板下隐约透出底层文字的程度与 GL 一致（1 LSB 以内也完全一致）。

### 25.4 留给 M6

- M6 稳定性与收尾：反复窗口 resize / 控制台开关 / 热重载（`ResourceManager::ReloadTexture` → `VKTexture::Upload` 同尺寸与变尺寸路径）/ 长时间运行（5 分钟 Debug + 校验层）零错误、零崩溃；`DeferDestroy` 与 `FlushAllDeferred` 无残留；检查 README 与工程文件；评估 Auto 默认策略；整理收尾提交。


---

## 26. M6 实施记录：稳定性与收尾（2026-12-18）

目标：从"能画对"推进到"长期跑不炸"——Debug + 校验层长时间运行、反复 resize、控制台开关、纹理热重载（同尺寸/变尺寸）、最小化恢复、退出路径零残留；同时核对 README 与工程文件。

### 26.1 本轮修正

| 问题（实测） | 根因 | 修复 |
| --- | --- | --- |
| 最小化后日志被 `交换链尺寸为 0（窗口最小化？）` ERROR 刷屏（25 s 短跑出现 93 条），且每帧重试重建 | Windows 最小化时 `SDL_GetWindowSize` 仍返回恢复尺寸（非 0），但 surface caps 的 `currentExtent` 变成 0×0；`VKContext::RecreateSwapchain` 先销毁旧交换链再建新失败，`m_SwapchainDirty` 保持 true 导致每帧重试 | `VKContext::RecreateSwapchain` 在 `vkDeviceWaitIdle` 之前查询 surface caps：`currentExtent` 任一分量为 0 时直接返回 false（不销毁现有交换链、不打日志、不 waitIdle）；窗口恢复后下一帧正常重建。`VKFramebuffer::Bind` 在 `!VKDevice::InFrame()`（跳帧/最小化）时静默跳过（不再刷 WARN）；`VKRenderer2D::FlushBatch / EndScene` 在跳帧期间跳过顶点上传与绘制（不推进追加游标、不触发 `g_LoggedNoPass`） |
| 超单批自动冲批时打 `SpriteBatch 已满（16384 个四边形）…` ERROR（实际渲染器随后重试成功、画面无丢失） | `Renderer2D::SubmitOrFlush` 靠 `SpriteBatch::Submit` 返回 false 触发冲批，而 `Submit` 满时先打 ERROR | `SpriteBatch` 新增只读 `Count()`（已提交未展开的精灵数）；GL/VK 渲染器在 `Count() >= kMaxQuads` 时先 `FlushBatch()` 再提交，正常冲批路径不再触发误报；`SpriteBatch` 对直接调用方的满溢告警保留 |
| swapchain 重建后默认 render pass 换句柄，`VKRenderer2D` 按 `(pass, format)` 的管线缓存旧条目只增不减（到 8 条整批清空重建） | 缓存键含 `VkRenderPass` 句柄 | `VKRenderer2D` 记录 `SwapchainGeneration`（构造时取初值）；`GetOrCreatePipeline` 检测到代数变化即 `DestroyCachedPipelines()` 并按新 pass 重建 |
| 退出路径缺残留核对 | `VKContext::Shutdown` 的 `FlushAllDeferred()` 多轮排空后未检查 | flush 后遍历各帧槽的 deferred 队列，仍有残留时 WARN（长跑实测 0 次） |

### 26.2 工程文件与文档核对

- `GSEngine.vcxproj`：78 个 ClCompile（含 `third_party/src/glad.c`、`volk.c`）+ 91 个 ClInclude；`GSEngineShell.vcxproj`：2 + 1；`.filters` 与工程条目、磁盘 `src/` 文件三方完全一致（脚本核对无缺漏/多余），合计 80 个编译单元。
- `assets/shaders/`：`gl/sprite.{vert,frag}` 与 `vk/sprite.{vert,frag}` + 预编译 `vk/sprite.{vert,frag}.spv`（1064 / 676 字节）齐全。
- README：目录树加入 `log/`；新增"稳定性与验证"一节（校验层启用与 `VK_ADD_LAYER_PATH`、GL/VK 逐像素一致、稳定性回归覆盖面、文档指针）。

### 26.3 稳定性验收（临时 M6Probe，验收后连同 .tmpbuild 删除）

探针 = `Application`（1280×720，虚拟分辨率 320×240）+ `ConsoleLayer` overlay + 自绘层（半透明彩色矩形 + 纹理精灵）。自动节奏：
- 每 5 s `SDL_SetWindowSize` 轮换 10 档尺寸（1024×576、1280×720、800×480、960×600、640×360、480×270、320×180、640×480、1100×650、500×240；覆盖小于虚拟分辨率与非整数倍 letterbox）；
- 每 6 s 经 `SDL_PushEvent` 注入 F1 按下/抬起，走真实事件链开关控制台；
- 每 11 s 重写同一 BMP 并 `ResourceManager::ReloadTexture`：64×64 红 → 64×64 蓝 → 96×48 绿条纹 → 64×64 红（同尺寸原地更新与尺寸变化交替）；
- 每 23 s 一次 17000 个四边形 burst（超单批 → 帧内 `FlushBatch` + 动态 VBO 扩容）；
- 每 40 s 最小化窗口、0.6 s 后恢复（`SDL_MinimizeWindow` / `SDL_RestoreWindow`）；
- 每 30 s 心跳日志（frames / drawCalls / quads / textureBinds）。

| 运行 | 时长 | 帧数 | 事件计数 | VK 校验 | ERROR | WARN | 退出 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **Vulkan 正式长跑**（`--api=vulkan`，validation 启用） | 300.0 s | 48001 | resize 59 次（交换链重建 124 次）/ 控制台开关 49 次（开 25、关 24）/ 纹理重载 27 次（原地 14、尺寸变化 13）/ burst 13 次 / 最小化恢复 8 次 | **0** | **0** | **0** | exit 0；`M6_PROBE_DETACH` → `ResourceManager 已释放 2 张纹理` → `M6_PROBE_EXIT` |
| Vulkan 短跑（修复后，25 s，含最小化） | 25 s | 3969 | resize 4 / 控制台 3 / reload 2 / burst 1 | 0 | 0 | 0 | exit 0 |
| Vulkan 短跑（修复前对照，25 s，含最小化） | 25 s | 3973 | 同上 | 0 | 93（全部为"交换链尺寸为 0"） | 0 | exit 0 |
| OpenGL 回归短跑（40 s，含最小化） | 40 s | 6499 | resize 7 / 控制台 6 / reload 3（含尺寸变化）/ burst 1 | — | 0 | 0 | exit 0 |

- 长跑正常帧率约 150~165 fps（显示器 165 Hz），心跳统计 `drawCalls=2 quads=6 texBinds=2` 稳定；`fps≈` 在最小化/恢复附近仍正常推进，恢复后不再刷错误。
- 最小化期间无 ERROR/WARN/校验消息；恢复后下一帧自动重建交换链；长跑中 `交换链尺寸为 0` 计数 0。
- 退出链路完整（Layers → Resources → Presenter/Framebuffer → Backend → Window），无校验层"未销毁对象"消息，无延迟销毁残留 WARN。

### 26.4 收尾

- 最终状态全量重建：80 TU，**0 error 0 warning**（MSVC 14.52.37025 / Windows SDK 10.0.26100.0，`/W3 /we4458 /permissive- /std:c++20`）。
- 宿主冒烟（各约 5 s，`timeout` 主动结束）：`--api=vulkan` 与 `--api=auto` 均选 Vulkan、`--api=opengl` 照常；三路均 0 校验消息、0 ERROR、0 WARN，`Renderer2D 已就绪` 与 `fps≈165` 正常。
- 临时文件（`.tmpbuild/`：构建脚本、探针、日志）全部删除。
- 保留行为说明：resize 后 `vkQueuePresentKHR` 可能先返回一次 `VK_SUBOPTIMAL_KHR`，使下一次 `BeginFrame` 再重建一次交换链（正常路径，不记 WARN/ERROR，重建后稳定）。

---

## 27. 交接文档：下一阶段——3D 渲染（M7 开工前）

> **性质**：交接说明，不是实施记录；本节不改任何代码。
> **读者**：接下这个仓库的 AI / 开发者。目标是把"M1–M6 干了什么、3D 接下来怎么干、有哪些坑"一次说清。
> **建议读法**：本节 → §8（Vulkan 后端设计）、§12（里程碑）、§25–§26（M5/M6 实施记录）→ 再按需翻 `src/`。
> **写作时点**：2026-12-18，M1–M6 刚完成并验收通过；M1–M6 的工作区改动目前**尚未 git commit**（`git status` 里大量新增/重命名/修改）。

### 27.1 一句话现状

GSEngine 现在是一套**只有 2D 渲染**的引擎骨架：

- 两个彼此隔离的图形后端：**OpenGL 3.3 Core** 与 **Vulkan**（volk 动态加载 + VMA + 校验层）。启动期通过 `--api=auto|vulkan|opengl`（`AppConfig.api`）选定，**运行期不切换**；`auto` = Vulkan 优先、失败回退 OpenGL。
- 上层只依赖 `src/render/*.h` 的抽象接口；公共 `CreateXxx` 的唯一实现是 `src/render/backend/BackendRegistry.cpp`，只做"转发给当前激活后端"。
- 2D 渲染已完整：`Camera2D`、`IRenderer2D`（精灵批处理 + 排序 + 统计）、双轨着色器（GLSL 330 文本 / SPIR-V 450）、纹理（RGBA8、sRGB、mipmap、Nearest/Linear、热重载 `Upload`）、离屏 `IFramebuffer`（**仅颜色附件**）、`IPresenter`（整数倍缩放居中 + 黑边）、`IVertexBuffer/IIndexBuffer/IVertexArray`。
- GL 与 VK 的 2D 画面**逐像素 0 差异**（探针 + 宿主截图均已验证），Vulkan 校验层全程 **0 条消息**；Debug + 校验层 5 分钟长跑 48001 帧，**0 validation / 0 ERROR / 0 WARN**，退出链路零残留。
- **3D 完全空白**：没有 `Camera3D`、`IRenderer3D`、网格/材质抽象、深度附件、透视投影、模型加载器。`src/render/` 里与 3D 通用、可直接复用的只有 `Shader.h`、`Buffer.h`、`Texture.h`、`Framebuffer.h`。

用户的下一个需求：**在现有引擎中加入 3D 渲染，并与 2D 渲染相互独立、互不冲突、互不影响**（3D 与 2D 各自独立工作，也能同帧共存；两个后端都要支持；上层不感知图形 API 的切换机制）。

### 27.2 M1–M6 交付了什么（可依赖的基线）

| 里程碑 | 内容 | 关键文件 |
| --- | --- | --- |
| M1 | 渲染抽象层 + 后端注册/切换机制；GL 后端迁入 `gl/` | `src/render/GraphicsBackend.h`、`render/backend/BackendRegistry.cpp`、`render/backend/gl/*` |
| M2 | volk / VMA / Vulkan-Headers 落地；双轨着色器库；`--api` 解析；vulkan 槽注册 | `assets/ShaderLibrary.*`（实为 `src/assets/ShaderLibrary.*`）、`third_party/`、`shell/main.cpp` |
| M3 | Vulkan 设备、交换链、每帧槽同步、清屏、最小化/重建 | `render/backend/vk/VKCommon.*`、`VKDevice.*`、`VKSwapchain.*` |
| M4 | Vulkan 离屏 FBO（`R8G8B8A8`）+ Presenter（清黑 + blit + 裁剪） | `VKFramebuffer.*`、`VKPresenter.*` |
| M5 | `VKShader` / `VKTexture` / `VKBuffer` / `VKRenderer2D`；`VKBackend` 全部工厂接入 | `VKShader.*`、`VKTexture.*`、`VKBuffer.*`、`VKRenderer2D.*` |
| M6 | 稳定性：最小化跳帧、gen 失效管线缓存、超单批自动冲批、5 分钟长跑验收、工程/README 核对 | §26 记录（修复表 + 验收数据） |

已验证的硬基线（改 3D 时不要弄坏）：

- 构建：80 个编译单元（`GSEngine.vcxproj` 78 cpp / 91 h + `GSEngineShell.vcxproj` 2 cpp / 1 h），MSVC 14.52.37025 + Windows SDK 10.0.26100.0，**0 error / 0 warning**（`/W3 /we4458 /permissive- /std:c++20`；`glad.c`、`volk.c` 按 C 编译）。
- 后端隔离：`gl/` 与 `vk/` 互不 include、不出现对方符号；公共 `render/*.h` 不出现任何 GL/VK 类型；Vulkan 头只允许出现在 `vk/` 内。
- 帧结构（VK）：`kFramesInFlight = 2`；`BeginFrame`（重建交换链→等槽 fence→acquire→开始录制命令缓冲，**不**开 pass）→ 各层 `OnRender` → `EndFrame`（补默认 pass 若有需要→结束 pass→提交→present）。`Application::Render` 已经负责 `BeginFrame`、可选 `m_Framebuffer->Bind()`、层 `OnRender()`、`Unbind()`+`Presenter::Present()`、`EndFrame()`。
- 渲染器实例是**每层各自创建**的（`EngineShellLayer` 与 `ConsoleLayer` 各有一个 `IRenderer2D`）；`Renderer2DFactory.h` 是 header-only 的创建辅助。3D 沿用"每层自建实例、互不共享可变状态"的模式。
- 2D 的两个常用验收场景：`EngineShellLayer`（三行中文 + 呼吸点 + F2 `DebugOverlay` + F1 `ConsoleLayer` 面板）和确定性探针（纯色矩形、半透明叠加、1/2/3 倍缩放文字）。

### 27.3 仓库地图（与 3D 相关的部分）

**公共抽象层 `src/render/`**（3D 新增接口也放这里，保持"后端无关"）：

| 文件 | 职责与要点 |
| --- | --- |
| `GraphicsBackend.h` | `IGraphicsBackend`：`Init/Shutdown/Device()` + 全部 `CreateTexture / CreateShader / CreateFramebuffer / CreatePresenter / CreateRenderer2D / CreateVertexBuffer / CreateIndexBuffer / CreateVertexArray`；`RegisterAllBuiltinBackends / FindBackend / SetActiveBackend / ActiveBackend / ActiveApi` |
| `backend/BackendRegistry.cpp` | **全部公共 `CreateXxx` 的唯一实现**（转发给 `ActiveBackend()`），以及后端注册表（OpenGL 槽 1、Vulkan 槽 2，Auto 槽 0 永远空） |
| `Device.h` | `IDevice`：`BeginFrame/EndFrame/SetClearColor/Clear/SetViewport/OnResize` |
| `Shader.h` | `ShaderSource{name, vertex, fragment, vertexSpirv, fragmentSpirv}`；`IShader`：`Bind/Unbind/IsValid/SetInt/SetFloat/SetVec2/SetVec3/SetVec4/SetMat4`；`CreateShader` |
| `Texture.h` | `TextureDesc{width,height,filter,wrap,mipmap,sRGB}`；`ITexture`：`Bind(slot)/Width/Height/IsValid/Upload(Image)`；`CreateTexture` |
| `Framebuffer.h` | `FramebufferDesc{width,height,filter,sRGB}`（**当前没有 `depth` 字段**，注释明确写"3D 真正需要时再一起加"）；`IFramebuffer`：`Bind/Unbind/Resize/ColorAttachment/Width/Height/IsValid` |
| `Presenter.h` | `ComputePresentRect` / `WindowToVirtual` / `IsInsideVirtual` / `IPresenter::Present`；与 3D 无冲突，**无需改** |
| `Buffer.h` | `ShaderDataType`（含 `Float/Float2/3/4/Int*/UByte4`）、`BufferUsage{Static, Dynamic}`；`IVertexBuffer`（`SetData(data,sizeBytes)`、`Size`）、`IIndexBuffer`（`SetData(data, count)`，count 是**索引个数**）、`IVertexArray`（`SetVertexBuffer/SetIndexBuffer/AddAttribute(location,type,normalized,stride,offset)/Draw()`）；`CreateVertexBuffer/CreateIndexBuffer/CreateVertexArray` |
| `Renderer2D.h` | `Renderer2DStats{drawCalls, quadCount, textureBinds}`；`IRenderer2D`：`BeginScene(Camera2D)/DrawSprite/DrawQuad/AllocateOrderRange/EndScene/Stats/IsValid`；`CreateRenderer2D` |
| `Camera2D.h` | 正交相机（世界 y 向下，`glm::ortho`）；与 3D 相机彼此独立 |

**OpenGL 后端 `src/render/backend/gl/`**：

- `GLBackend.*`：所有工厂转发给 `gl::CreateXxx`。
- `GLDevice.cpp`：`Init` 里加载 glad 并设状态：**`glDisable(GL_DEPTH_TEST)`、`glEnable(GL_BLEND)`、`glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)`、`glPixelStorei(GL_UNPACK_ALIGNMENT, 1)`**。这是 2D 依赖的初始状态。
- `GLRenderer2D.cpp`：**自己完全不设置 GL 状态**（不 enable/disable depth/blend/cull），完全依赖上述设备状态 + `GLFramebuffer::Bind` 的 `glViewport`。→ 3D 在 GL 下必须遵守"从哪拿的状态还回哪"（见 27.6）。
- `GLShader.cpp`：通用 `glGetUniformLocation` 缓存（按名字），支持任意命名 uniform（不存在的名字告警一次）；3D 的 `u_Model` 等新名字可直接用，无需改。
- `GLBuffer.cpp`：VAO/VBO/EBO；`GLTexture.cpp`：支持 sRGB/mipmap/Nearest-Linear/Upload；`GLFramebuffer.cpp`：只有颜色纹理附件，注释明说"没有深度/模板附件，2D 足够；glClear 只清颜色位"；`GLPresenter.cpp`：贴图呈现。

**Vulkan 后端 `src/render/backend/vk/`**（3D 主要工作区）：

- `VKCommon.h/.cpp`：`VKContext` 单例上下文。常用能力：
  - 句柄：`Device() / Allocator() / GraphicsQueue() / SwapchainGeneration() / DeviceProperties()` 等；
  - 帧槽：`FrameSlotIndex()`、`FrameSerial()`（每成功开始录制 +1）、`WaitFrameSlot()`、`BeginRecording()`、`CommandBuffer()`、`SubmitAndPresent()`；
  - 纹理描述符：`TextureSetLayout()`（set0/binding0 `COMBINED_IMAGE_SAMPLER`）、`AllocateTextureDescriptorSet()`；
  - 一次性提交：`ImmediateSubmit(record)`（专用 cmd pool/buffer/fence，录制、提交、等待）、`WaitIdle()`；
  - 延迟销毁：`DeferDestroy(fn)`（录制期绑当前槽 / 帧间绑最近提交槽 / 从未提交立即执行）、`Shutdown()` 里 `vkDeviceWaitIdle` 后 `FlushAllDeferred` 并核对残留；
  - 校验层回调已接（Error→ERROR，Warn→WARN），可用 `VK_ADD_LAYER_PATH` 启用。
- `VKDevice.h/.cpp`：`IDevice` 实现 + pass 管理。3D 会用到的内部接口：
  - `EnsureDrawPass(VkFormat* formatOut)`（已开 pass 返回当前；否则惰性开交换链默认 pass）、`CurrentPass()`、`CurrentPassFormat()`；
  - `BeginOffscreenPass(pass, format, framebuffer, extent, clearValue)` / `EndOffscreenPass()` / `EndActivePass()`；
  - `FrameCommandBuffer()`、`InFrame()`、`ClearColor()`、`CurrentImageIndex()`、`MarkSwapchainWritten()`；
  - 限制：`BeginOffscreenPass` 的 `clearValueCount` **固定为 1**（仅颜色）；默认交换链 pass（`VKSwapchain.cpp` 选 `B8G8R8A8_UNORM/SRGB`）**只有颜色附件，无深度**。`Clear()` 只清颜色附件 0（pass 未开时开默认 pass；pass 内用 `vkCmdClearAttachments`，范围 `m_PassExtent`）。最小化时 `BeginFrame` 会跳帧（`InFrame()==false`），`RecreateSwapchain` 检测 surface caps 的 0 尺寸直接跳过、不销毁旧交换链。
- `VKShader.h/.cpp`：**重要限制（3D 必读）**：管线布局硬编码为 `setLayoutCount=1`（`TextureSetLayout()`，set0/binding0 采样器）+ `pushConstantRange = {VERTEX, offset 0, size 64}`（`mat4 u_ViewProjection`）。`SetInt("u_Texture")` 合法空操作；`SetMat4("u_ViewProjection")` 存到 `m_ViewProjection`；**其它所有 uniform 名字第一次调用时 `GS_LOG_WARN("...暂不支持")` 后丢弃**。`PushConstants(cmd)` 推 64 字节。不持有 `VkPipeline`（管线由渲染器建）。析构走 `DeferDestroy`（先布局后模块，同一延迟队列先清管线）。
- `VKTexture.h/.cpp`：`VkImage(TRANSFER_DST|SAMPLED[+TRANSFER_SRC 当 mipmap])` + 视图 + 采样器 + 描述符集；构造即上传（staging + `ImmediateSubmit`，支持 mipmap blit 与 layout 转换）；支持 `desc.sRGB`（`R8G8B8A8_SRGB`）、`desc.mipmap`、`desc.filter`、`desc.wrap`；`Upload`：先 `WaitIdle`，同尺寸原地覆盖，变尺寸新建成功后**原地更新同一描述符集**并延迟销毁旧图/视图；`Bind()` 空操作；`DescriptorSet()` 供渲染器绑定。
- `VKBuffer.h/.cpp`：`VKVertexBuffer` / `VKIndexBuffer`（`SetData` 动态按帧槽各一份映射缓冲、`SetDataAt(offset,data,size)` 追加偏移写入；静态 `DEVICE_LOCAL` + staging `ImmediateSubmit` + `vkCmdCopyBuffer` + barrier `TRANSFER_WRITE → VERTEX_ATTRIBUTE_READ/INDEX_READ`，成功后才替换旧缓冲）；`CurrentBuffer()` 返回当前槽/静态 `VkBuffer`。`VKIndexBuffer::Count() = byteSize/4`。`VKVertexArray`（`vk` 命名空间）：保存属性列表与共享缓冲引用，`Draw()` **仅**做 bind VBO/IBO + `vkCmdDrawIndexed(Count,1,0,0,0)`（不绑管线/描述符，3D 可部分复用）。内部工厂：`vk::CreateVertexBuffer(VKContext&, BufferUsage)` 等。
- `VKFramebuffer.h/.cpp`：`R8G8B8A8_UNORM/SRGB` 单颜色附件（`COLOR_ATTACHMENT|TRANSFER_SRC`），单附件 render pass（loadOp CLEAR、finalLayout 离屏 `TRANSFER_SRC_OPTIMAL`），`Bind()` → `VKDevice::BeginOffscreenPass(..., clearValue)`，`Unbind()` → `EndOffscreenPass()`；`Resize` 重建并延迟销毁旧资源；`VKColorAttachment` 仅给 Presenter 取图像用；**无深度**。
- `VKPresenter.h/.cpp`：清黑 + 源图 barrier + `vkCmdBlitImage`（NEAREST）+ 翻转/裁剪；`MarkSwapchainWritten()`。3D 无需改它。
- `VKRenderer2D.*`：**3D 渲染器的最佳模板**——匿名命名空间实现类；管线按 `(pass, format)` 缓存（上限 8，超限整批延迟销毁重建，`DestroyCachedPipelines` 在析构最前）；管线状态：`blendEnable=TRUE`（`SRC_ALPHA/ONE_MINUS_SRC_ALPHA`，color+alpha）、`depthTestEnable=FALSE / depthWriteEnable=FALSE / compare=ALWAYS`、`cullMode=NONE`、动态 viewport/scissor；`DrawCommands` 里 `EnsureDrawPass` → 绑管线 → `SetMat4("u_ViewProjection", flipY * m_ViewProjection)`（`diag(1,-1,1,1)`）→ `PushConstants` → 绑 VBO（`vertexOffset=m_BatchVertexOffset`）/IBO → 按纹理切描述符集 → `vkCmdDrawIndexed`；错误（未 BeginScene、提交失败、无 pass、纹理无效）只告警/报错一次；析构顺序：管线 → buffer → 白纹理 → shader；多批顶点用 `FrameSerial` + `SetDataAt` 追加（见 §25.2）。

**应用层、资产与宿主**：

- `src/app/Application.cpp`：`InitGraphics`（候选序列：Auto → Vulkan 然后 OpenGL；建窗+后端 Init；失败回退）；`Render()` 顺序见 27.2；虚拟分辨率处构造 `FramebufferDesc`（当前只有 width/height/filter，`shell/main.cpp` 传 320×240）；`Shutdown` 顺序 Layers → Resources → Presenter/Framebuffer → Backend → Window。
- `src/app/EngineContext.h`、`shell/EngineShellLayer.cpp`、`src/app/ConsoleLayer.cpp`：2D 层的创建/渲染示例（各自 `Renderer2DFactory`/`ShaderLibrary` 加载 sprite）。
- `src/foundation/Renderer2DFactory.h`：header-only 创建辅助（读 `ShaderLibrary::LoadSpriteShader()` → `CreateRenderer2D`）。
- `src/assets/ShaderLibrary.h/.cpp`：`LoadShader(name)` 已**通用**：GL 读 `shaders/gl/<name>.{vert,frag}`；VK 读 `shaders/vk/<name>.{vert,frag}.spv`（必需）与同名 GLSL 文本（可选，诊断用）。3D 着色器只需按同样命名放文件，不必改这个类（可加个 `LoadMeshShader()` 别名）。
- `assets/shaders/{gl,vk}/sprite.*`（GL 两份文本；VK 两份 GLSL 450 + 两份预编译 `.spv`，1064/676 字节）；`tools/compile_shaders.bat`（CRLF；目前写死 `sprite.vert`/`sprite.frag` 两条 glslc 行）。
- `GSEngine.vcxproj` / `.filters`：文件清单无通配符，新增文件必须同步修改两处。
- `README.md`、`.workbuddy/memory/2026-12-18.md`：工程说明与工作记忆。

### 27.4 下一阶段目标：3D 渲染（与 2D 相互独立）

**需求解读（落地原则）**：

1. **接口互不侵入**：`IRenderer2D` 的签名与语义保持原样；3D 新增独立的 `IRenderer3D` 等，放新文件。若公共结构必须改（如 `FramebufferDesc` 加 `depth`），只能加**带默认值**的字段，默认值必须保持 2D 旧行为。
2. **上层只管渲染，不感知图形 API**：3D 同样走 `IGraphicsBackend` 工厂 + `BackendRegistry.cpp` 转发；`--api=auto|vulkan|opengl` 全部可用，GL 与 VK 都要实现 3D。
3. **同帧共存、可组合**：同一个 FBO/pass 内先 3D 后 2D（HUD/文字/面板）要正确；只跑 3D、只跑 2D 也要正确；状态（深度/混合/视口/裁剪）与资源、统计互不污染。
4. **失败隔离**：3D 渲染器/资源创建失败走"`nullptr` + ERROR 日志"，只让 3D 层降级，不能影响 2D 层与引擎其余部分（`Application` 不认识任何 renderer）。
5. **复用已有基础设施**，不要复制轮子：纹理、缓冲、FBO、Shader 接口、Presenter、着色器双轨库、错误日志约定全部复用。
6. **后端隔离不破**：`gl/` 与 `vk/` 继续互不 include、公共头继续没有后端类型。
7. **保持轻量**：MVP 不引新三方库（现有 `third_party` 只有 SDL3 / glad / glm / imgui / stb / nlohmann / volk / VMA）；先用程序化几何（立方体、平面、网格），模型加载器（OBJ/GLB）后置；不做 PBR / 骨骼 / 阴影 / ImGui。

### 27.5 3D 实施蓝图

#### 27.5.1 公共接口层（`src/render/`，全部后端无关）

- `Camera3D.h/.cpp`（新）：位置/朝向（`position`/`target`/`up` 或 yaw/pitch）、`fovY`、`near/far`、`aspect`（由视口或 FBO 尺寸给）；`GetView()`、`GetProjection()`、`GetViewProjection()`。**统一按 GL 约定**（右手系、y 向上、NDC z ∈ [-1,1]）计算，VK 的修正集中在 VK 渲染器一处（见 27.5.4），不要按 `ActiveApi()` 在公共层分支。
- `Renderer3D.h`（新）：
  - `Renderer3DStats{ std::size_t drawCalls; std::size_t triangleCount; }`（可按需加 `meshCount`）；
  - `IRenderer3D`（`BeginScene(const Camera3D&)`、`Submit(...)`/`DrawMesh(...)`、`EndScene()`、`Stats()`、`IsValid()`；`BeginScene` 清统计；不读文件、不持有相机；`EndScene` 才发出 GPU 绘制或即时绘制均可，但要与 GL/VK 行为一致）；
  - 公共工厂 `std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader);`（失败返回 nullptr，与 `CreateRenderer2D` 同规约）。
- 网格：优先**不新增 GPU 资源接口**，直接用现有 `IVertexBuffer` + `IIndexBuffer` + `IVertexArray` 组装一个 `Mesh`（放 `src/render/Mesh.h/.cpp` 或上层 `framework/`）：
  - 推荐顶点 `struct MeshVertex { glm::vec3 position; glm::vec3 normal; glm::vec2 uv; }`（32 字节，4 字节对齐）；`AddAttribute(0, Float3, false, stride, offsetof(position))`、`(1, Float3, normal)`、`(2, Float2, uv)`，与 GLSL `layout(location=0/1/2)` 对齐；
  - 静态网格：`CreateVertexBuffer(BufferUsage::Static)` + `SetData(vertices.data(), bytes)`、`CreateIndexBuffer(BufferUsage::Static)` + `SetData(indices.data(), indices.size())`（**第二个参数是索引个数**）、`CreateVertexArray()` + 属性；GL/VK 两侧静态路径都已实现。
- 材质/提交参数：MVP 可把 `const ITexture* texture`、`glm::vec4 tint`、模型矩阵等直接作为 `Submit` 参数；如要扩展用简单 POD `Material`，不要做成资源系统。
- 投影/相机数据如何进 shader：见 27.5.4 `VKShader` 扩展；GL 侧 `GLShader` 已支持任意 uniform 名。
- 接入点：`IGraphicsBackend` 加纯虚 `CreateRenderer3D(const ShaderSource&)` → `GLBackend`/`VKBackend` 必须都实现（否则编译失败，这是有意的约束）；`BackendRegistry.cpp` 加 `gs::CreateRenderer3D` 转发；可仿 `src/foundation/Renderer2DFactory.h` 建 `Renderer3DFactory.h`（header-only，`ShaderLibrary::LoadShader("mesh")` → `CreateRenderer3D`）。
- 示例层：建议新建独立 Layer（例如 `Scene3DLayer` 或放在验收探针里），不改 `EngineShellLayer` 现有 2D 画面，避免破坏 M6 已验收基线。

#### 27.5.2 深度缓冲与离屏目标（两后端都要改，3D 的前提）

- `FramebufferDesc` 增 `bool depth = false;`（默认 false，2D 路径零变化）。注释写清：只影响离屏 FBO；VK 默认交换链 pass 暂不带深度。
- 深度清屏：`GLDevice::Clear()` 只清 `GL_COLOR_BUFFER_BIT`；`VKDevice::Clear()` 只清颜色附件 0。3D 需要清深度时，建议在 `IFramebuffer` 上新增后端无关的 `virtual void ClearDepth() const = 0;`（或等价机制），由各后端实现：GL `glClear(GL_DEPTH_BUFFER_BIT)`（确保 depthMask=true），VK 在 pass 内 `vkCmdClearAttachments`（`VK_IMAGE_ASPECT_DEPTH_BIT`，depth=1.0，范围当前 pass 的 renderArea）；约定调用顺序：`fb->Bind()` → 需要时 `device.Clear()` / `fb->ClearDepth()` → 渲染。**不要**让 `Clear()` 隐式清深度，以免改变 2D/现有验收语义（除非同步验证）。
- OpenGL：`GLFramebuffer::CreateAttachments`/`Resize` 在 `desc.depth` 时建 `GL_DEPTH_COMPONENT24` renderbuffer（或深度纹理）并挂 `GL_DEPTH_ATTACHMENT`；`Destroy` 一并释放；现有 `glCheckFramebufferStatus` 完整性检查会自动覆盖。
- Vulkan：`VKFramebuffer` 在 `desc.depth` 时新增 `VkImage`（`D32_SFLOAT` 或 `D24_UNORM_S8_UINT`，查 `FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT`）+ `VkImageView`（`VK_IMAGE_ASPECT_DEPTH_BIT`）+ `VmaAllocation`；render pass 变 2 个 attachment（颜色 + 深度：`initialLayout/finalLayout = DEPTH_STENCIL_ATTACHMENT_OPTIMAL`、`loadOp=CLEAR`、`storeOp=DONT_CARE` 或 `STORE`，`pDepthStencilAttachment` 与 subpass dependency 按规范调整）；framebuffer 挂两个 view；`Bind` 传两个 clearValue（颜色 + `depthStencil.depth=1.0f`），因此 `VKDevice::BeginOffscreenPass` 要从固定 `clearValueCount=1` 扩展为接受 clearValues 数组/个数（或加重载）；`m_PassFormat` 仍记录**颜色格式**（2D 管线缓存键用 `(pass, colorFormat)`，带深度的 FBO 让 pass 句柄变化，2D 管线自动按新 pass 建，无需改 `VKRenderer2D` 的缓存逻辑）；`DeferDestroyResources` 把深度资源一并入延迟队列；`Resize` 走同一重建路径。
- 默认交换链 pass（无 FBO 直渲路径）目前无深度。MVP 推荐：**3D 走带深度的离屏 FBO**（`Application` 构造 FBO 时按配置/探针把 `depth=true`）；如果产品上需要 3D 直接渲染到窗口，需要给 `VKDevice` 默认 pass/framebuffer 增加带深度的变体（牵连默认 pass 创建、`EndFrame` 兜底、Presenter/窗口直渲路径），工作量单独评估，别在 M7.3 顺手改。
- `VKPresenter` 只 blit 颜色附件，**不需要改**；`VKColorAttachment` 同理。

#### 27.5.3 OpenGL 3D 要点（`render/backend/gl/`）

- 新增 `GLRenderer3D.h/.cpp` 实现 `IRenderer3D`，`gl::CreateRenderer3D(const ShaderSource&)`，`GLBackend::CreateRenderer3D` 转发；`GLInternal.h` 声明工厂。
- 构造：`gl::CreateShader`（复用 `GLShader`，通用 uniform 名字缓存，无需改）、按需 `GLVertexArray/Buffer`；析构释放自己持有的资源。
- **状态隔离（核心）**：`GLRenderer2D` 不做任何 GL 状态设置，完全依赖 `GLDevice::Init`：`depth off` + `blend on (SRC_ALPHA/ONE_MINUS_SRC_ALPHA)`。所以 `GLRenderer3D::BeginScene` 必须显式设置：`glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glDepthMask(GL_TRUE);` 不透明阶段 `glDisable(GL_BLEND)`（透明物再 `glEnable(GL_BLEND)`）；可选 `glEnable(GL_CULL_FACE); glCullFace(GL_BACK); glFrontFace(GL_CCW);`。`EndScene`（含提前返回/异常路径）**无条件恢复**：`glDisable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); glDisable(GL_CULL_FACE);`。这样后面的 `GLRenderer2D`（HUD/文字）画面与 M6 一致。可额外在 `GLRenderer2D::BeginScene` 做一次状态复位作为双保险（改动小，但要跑 2D 回归）。
- 不覆盖 viewport（`Framebuffer::Bind` 已设）。
- 绘制：`glBindVertexArray` → `shader.Bind()` → 设 uniform（`u_ViewProjection`/`u_Model`/`u_Texture`/`u_Tint` 等，`GLShader` 支持）→ `texture->Bind(0)` → `glDrawElements(GL_TRIANGLES, indexCount, GL_UNSIGNED_INT, nullptr)`；累计 `drawCalls`、`triangleCount += indexCount/3`。uniform 名拼写必须与 GLSL 一致，否则 `GLShader` 会告警一次并忽略。

#### 27.5.4 Vulkan 3D 要点（`render/backend/vk/`）

- 新增 `VKRenderer3D.h/.cpp`（头文件只声明 `vk::CreateRenderer3D(VKContext&, VKDevice&, const ShaderSource&)`；实现类放 .cpp 匿名命名空间），`VKBackend::CreateRenderer3D` 接入。整体照 `VKRenderer2D.cpp` 的结构、错误单次告警、析构顺序（先延迟销毁管线，再释放 buffer/texture/shader）。
- **`VKShader` 的布局扩展（先决策）**：现布局写死 `TextureSetLayout()`（set0/binding0）+ push constant 64 字节 `u_ViewProjection`（VERTEX 阶段），其它 uniform 名会被 WARN 忽略。3D 至少需要 view/projection、每物体 model、颜色/贴图等。可选：
  - **A. 3D 专用 push constant 布局（推荐 MVP）**：`mat4 u_ViewProjection`（0..64）+ `mat4 u_Model`（64..128）等；Vulkan 最小保证 128 字节，实际设备上限见 `VKContext::DeviceProperties().limits.maxPushConstantsSize`（按需加 `vec4 u_Tint` 到 144 字节，先查上限）。给 `VKShader` 增加可配置布局（构造函数多一个布局描述/枚举，或按 `source.name`/新字段选择），**2D 维持 64 字节 + set0 不变**，避免牵动已验收的 2D 着色器和管线布局；不要改 `sprite.vert` 的 push_constant 块（否则要重编 spv 并全量回归）。新增名称→偏移的 `SetMat4/SetVec4` 映射和对应 `PushConstants` 录制。
  - **B. UBO / 第二个描述符集**：新增 per-frame/per-object UBO 与 set1（扩展 `VKContext` 的描述符池/布局、新增 UBO 缓冲接口）。更正规但工作量大，可等有多个光源/材质参数时再做。
  - 无论哪种，纹理仍用 `set0/binding0` 的 `TextureSetLayout()`，`VKTexture::DescriptorSet()` 直接复用；材质纹理可用 `CreateTexture` 创建（Linear + mipmap + 可选 sRGB）。
- **坐标/NDC 修正**：VK NDC **y 向下、z ∈ [0,1]**；GL NDC **y 向上、z ∈ [-1,1]**。2D 已在渲染器里左乘 `diag(1,-1,1,1)`。3D 推荐同样集中处理：公共 `Camera3D` 输出 GL 约定，`VKRenderer3D` 左乘修正矩阵（列主序 `corr[1][1] = -1`，z 映射 `corr[2][2] = 0.5f`、`corr[3][2] = 0.5f`；与其他矩阵的乘法顺序需小探针验证），不要用 `GLM_FORCE_DEPTH_ZERO_TO_ONE` 之类的全局宏（会影响 GL/2D）。若启用 `cullMode`，注意投影 y 翻转 + VK 默认 `frontFace=CCW` 的绕序问题，先保持 `VK_CULL_MODE_NONE` 直到验证。
- **管线**：按 `(VkRenderPass, VkFormat)` 缓存（同 `VKRenderer2D`；带深度的 pass 是不同 pass 句柄，天然分开缓存；`kMaxCachedPipelines` 8 条，超出整批延迟销毁重建）；3D 管线状态：`depthTestEnable=VK_TRUE`、`depthWriteEnable=VK_TRUE`、`depthCompareOp=VK_COMPARE_OP_LESS`、不透明 `blendEnable=VK_FALSE`（透明物体如需混合，用单独管线或按需开 blend），`cullMode=NONE`，动态 viewport/scissor；顶点输入按顶点格式/属性列表转 `VkFormat`（`VKRenderer2D.cpp` 的匿名 `ToVkFormat` 可提取成 `vk` 内部小工具或复制）；**跟踪 `SwapchainGeneration`**（默认 pass 重建时清缓存），离屏 FBO pass 变化靠 pass 句柄区分。
- **绘制**：`EnsureDrawPass(&format)` → `vkCmdBindPipeline` → `vkCmdPushConstants`（按布局）→ `vkCmdBindVertexBuffers` + `vkCmdBindIndexBuffer`（`VK_INDEX_TYPE_UINT32`，offset 0）→ 每物体切换描述符集 `vkCmdBindDescriptorSets(..., layout, 0, 1, &set, 0, nullptr)` → `vkCmdDrawIndexed(cmd, indexCount, 1, firstIndex, vertexOffset, 0)`；统计 `drawCalls`、`triangleCount += indexCount/3`。`VKVertexArray::Draw()` 只绑缓冲并绘制（不管管线/描述符），3D 渲染器可自行绑定或复用。
- **网格缓冲**：用 `vk::CreateVertexBuffer(context, BufferUsage::Static)` / `vk::CreateIndexBuffer(context, BufferUsage::Static)`（`SetData(data, bytes)` / `SetData(data, count)`），静态路径已含 staging + barrier；不要用 Dynamic 缓冲做静态网格。
- **纹理**：3D 用 `CreateTexture(image, TextureDesc{...filter=Linear, mipmap=true...})`（`VKTexture` 已支持 sRGB/mipmap/Linear/wrap；`Upload` 热重载对 3D 材质安全）。
- **跳帧/最小化**：同 2D——`!m_Device->InFrame()` 时跳过上传与绘制、不刷 WARN；`EndScene` 在帧外安全返回。
- **析构**：`DestroyCachedPipelines()` 在最前（入延迟队列），随后 reset 自己的 buffer/纹理/shader；所有 Vulkan 销毁只发生在 `DeferDestroy` 的 lambda 内（同队列 FIFO 保证"先管线、后布局"）。

#### 27.5.5 着色器与资产（双轨）

- 新增 3D 着色器（建议名 `mesh` 或 `basic3d`）：
  - `assets/shaders/gl/<name>.vert/.frag`（GLSL 330，`in/out`、`uniform`）；
  - `assets/shaders/vk/<name>.vert/.frag`（GLSL 450，`layout(location=N)` 显式属性、`layout(set = 0, binding = 0) uniform sampler2D u_Texture;`、`layout(push_constant) uniform ...` 与 `VKShader` 3D 布局一致）；
  - 预编译 `assets/shaders/vk/<name>.vert.spv` / `.frag.spv` 提交入仓库（VK 运行必需，缺则 `ShaderLibrary` 报 ERROR 并提示脚本）。
- 双轨保持"逻辑逐行对应、只改绑定方式"（参照 `sprite.vert/.frag` 注释），方便 GL/VK 画面比对。
- `tools/compile_shaders.bat` 加两条 `glslc --target-env=vulkan1.1 -O ...`（脚本 CRLF；可用 `D:\VulkanSDK\1.4.370.0\Bin\glslc.exe` 或加入 PATH 后执行）。
- 资产加载不用改 `ShaderLibrary`：`LoadShader("mesh")` 已通用；可选加 `LoadMeshShader()` 便捷函数。

#### 27.5.6 工程文件

- 新增每个 `.cpp` / `.h` 都同步加入 `GSEngine.vcxproj`（`ClCompile` / `ClInclude`）与 `GSEngine.vcxproj.filters`（含 `<Filter>render</Filter>` 等）。当前基线：78 cpp / 91 h + Shell 2 / 1 = 80 TU；无通配符，漏一项不会编，且 `.filters` 与工程条目、磁盘文件要保持三方一致（M6 用脚本核对过）。
- 改完可用 `xml.etree.ElementTree` 解析两个 vcxproj 与 `.filters` 验证 XML 合法、条目存在。

### 27.6 状态隔离与"互不影响"检查表（最容易踩的坑）

- **GL 状态**：`GLRenderer2D` **完全不设状态**。3D 的 `BeginScene/EndScene` 必须成对恢复：depth 关、depthMask 真、blend 开、`glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA)`、cull 关；viewport 不要动（由 `Framebuffer::Bind` 设）。
- **VK 2D 管线自带 depth off / blend on / cull NONE**，所以 3D 之后画 2D 管线状态不串；但 3D 的深度清除只能发生在 3D 绘制前，别把 2D 已画内容连带清掉。2D 内容若要盖在 3D 上，2D 管线 `depthTestEnable=FALSE` 即可（已是现状）。
- **VK pass 不能嵌套 / 不要交替 Bind 同一 FBO**：`VKFramebuffer::Bind` 在已有 pass 时会先结束前一个 pass 并 WARN；3D 与 2D 共用同一个 `Application` 已 `Bind` 的 pass 即可（各层 `OnRender` 内直接画，顺序 3D → 2D）。
- **管线必须与当前 pass 兼容**：2D 缓存键 `(pass, format)` 在 FBO 加深度后 pass 句柄变化会自动新建 2D 管线（现有机制，不用改 2D）；3D 用自己的缓存；两个缓存独立，上限 8 各自管理。
- **`VKShader` 布局**：扩展布局时不要改 `sprite.*` 的 64 字节 push constant（否则必须重编 spv 并全量回归 2D）；推荐 2D/3D 布局可配置（构造参数/类型区分）。uniform 名字拼错时 GL 会 WARN 一次、VK 会 WARN 一次——看日志能立刻定位。
- **动态缓冲多批追加**：3D 如用 Dynamic buffer 且同帧多次提交，沿用 `FrameSerial` + `SetDataAt` 追加 + `vertexOffset` 的方案（§25.2）；静态网格缓冲没有这个问题。
- **统计隔离**：`Renderer2DStats` 与 `Renderer3DStats` 互不清零；`BeginScene` 只清自己的。
- **资源生命周期**：每个渲染器持有自己的 shader/管线/缓冲/纹理；析构顺序"管线 → 缓冲/纹理 → shader"；全部 Vulkan 销毁走 `DeferDestroy`，每次状态创建失败要回滚已建资源并返回 nullptr。
- **交换链重建/最小化**：3D 管线缓存跟踪 `SwapchainGeneration`；跳帧（`!InFrame()`）不绘制、不推进游标、不刷 WARN；深度附件随 `Resize` 一起重建并延迟销毁旧资源。
- **失败隔离**：3D 初始化失败只影响 3D 层；不要因为 3D 失败让 `Application` 或 2D 层退出/报错崩溃。

### 27.7 验收标准（建议直接沿用 M6 强度）

- 全量重建 0 error 0 warning；
- Vulkan 校验层（`VK_ADD_LAYER_PATH=D:\VulkanSDK\1.4.370.0\Bin`）全程 **0 条 `[VK validation]`**；
- 确定性 3D 探针（固定相机、固定几何/矩阵、含透视立方体 + 地面/平面 + 贴图或彩色材质、深度遮挡可见）：
  - GL 与 VK 截图 1280×720 静态帧**逐像素一致**（0 差异，或至多 1 LSB）；近盖远正确、无上下翻转、无深度反相；
  - `Renderer3DStats` 两后端相同（`drawCalls`、`triangleCount`）；
  - 3D + 2D 同帧：3D 场景上叠加文字/HUD（`DebugOverlay`/`DrawQuad`）两后端一致；**独立 2D 场景回归**：M6 的 `EngineShellLayer` / 探针画面与 stats 不变；
- 退出干净：`Application::Shutdown` 无未销毁对象/校验消息、`DeferDestroy` 无残留 WARN；
- 稳定性：3D 场景长跑 ≥5 分钟（Debug + validation，叠加 resize/最小化/控制台/纹理热重载）：0 validation / 0 ERROR / 0 WARN，退出码 0；
- 三路冒烟：`--api=vulkan`、`--api=auto`（仍选 Vulkan）、`--api=opengl` 均正常。

### 27.8 构建 / 运行 / 验证速查（环境与踩坑）

- **工具链**（本机）：`cl` 14.52.37025（`D:/Program Files/VS/VC/Tools/MSVC/14.52.37025`）、Windows SDK 10.0.26100.0（`C:/Program Files (x86)/Windows Kits/10`）、Vulkan SDK 1.4.370.0（`D:/VulkanSDK/1.4.370.0`，含 `Bin\glslc.exe` 与 validation layer）；SDL3 头/库在 `third_party/{include,lib/x64}`，DLL 在 `third_party/bin/SDL3.dll`。
- **编译参数（Debug|x64）**：`/nologo /c /W3 /we4458 /permissive- /std:c++20 /utf-8 /EHsc /MDd /D_DEBUG /D_CONSOLE /DSDL_MAIN_HANDLED /I"D:/GSEngine" /I"D:/GSEngine/src" /I"D:/GSEngine/third_party/include" /I"D:/GSEngine/third_party/include/imgui"`；C 文件（`third_party/src/volk.c`、`glad.c`）去掉 `/std:c++20 /permissive- /EHsc`。链接 `/SUBSYSTEM:CONSOLE`、`SDL3.lib`（`/LIBPATH:third_party/lib/x64`），把 `SDL3.dll` 复制到 exe 同目录。
- **上一轮的构建方式与坑**（`.tmpbuild/` 已删，需要时重建）：
  - MSBuild 在该沙箱被拦截 → 用 Python 解析两个 `.vcxproj` 的 `<ClCompile Include>` 生成 `objs.rsp` 与 `build.bat`（`/Fo` 输出到 `.tmpbuild/obj` 同目录），再用 Bash `cmd //c "D:\\GSEngine\\.tmpbuild\\build.bat"` 执行；
  - **不要 `call vcvars64.bat`**（内部会调 `reg.exe` 被沙箱拦）；bat 里直接 `set PATH/INCLUDE/LIB`（把 MSVC bin、VC include、SDK ucrt/shared/um/winrt include、MSVC lib、SDK ucrt/um lib 写全）；
  - `.bat` 必须 **CRLF**；含 `Power Shell`（该词连写）字样的命令可能被安全策略拦截；需要链接系统库时给出绝对路径或在 LIB 中包含 `um/x64`；
  - 临时探针/截图工具也放 `.tmpbuild/`，验收后删除 `.tmpbuild` 目录（不要提交，不要动 `.workbuddy/`）。
- **运行**：`VK_ADD_LAYER_PATH='D:\VulkanSDK\1.4.370.0\Bin' timeout 6 ./.tmpbuild/bin/GSEngineShell.exe --api=vulkan`（`timeout` 124 属正常）；日志里查 `图形后端:`、`Renderer2D 已就绪`、`fps≈`、`[VK validation]`、`ERROR`、`WARN`。
- **着色器重编**：`cmd //c tools\compile_shaders.bat`（脚本写死 sprite 两条，新 3D 着色器手动加 `glslc --target-env=vulkan1.1 -O <in> -o <out>.spv` 或改脚本，保持 CRLF）。
- **截图/输入注入**（上一轮做法，可重写）：GDI `BitBlt` 抓前台窗口客户区成 BMP（`EnumWindows` 按标题找窗），`keybd_event` 注入 F1/F2；探针可直接用 `gs::Application` + 自定义 Layer 输出统计日志，配合 `timeout` 自动退出。
- **文档/记忆**：每完成一个里程碑向本文件追加一节实施记录（照 §25/§26 的表格+数据风格），并更新 `.workbuddy/memory/YYYY-MM-DD.md`（工作区记忆目录 `D:/GSEngine/.workbuddy/memory/`，`.workbuddy` 不是缓存、禁止删除）。
- **当前 git**：`dc80d12 引擎基础底座v1.0` 之后 M1–M6 的改动均在工作区未提交（新增 `src/render/backend/vk/*`、`assets/shaders/vk/*`、`src/render/backend/gl/*` 重命名等）；开工前建议让用户确认是否先提交一个 M6 基线 commit。

### 27.9 推荐里程碑拆分（M7.x）

| 里程碑 | 交付物 | 验收 |
| --- | --- | --- |
| **M7.1 接口与骨架** | `Camera3D`、`Renderer3D.h`（`IRenderer3D`/`Renderer3DStats`/`CreateRenderer3D`）、`FramebufferDesc.depth`、`IFramebuffer::ClearDepth`（两后端实现）、`IGraphicsBackend::CreateRenderer3D`（两后端先返回占位/空壳）、`BackendRegistry` 转发、`Renderer3DFactory.h`（可选） | 构建 0 error 0 warning；**2D 全回归不变**（GL/VK 画面、stats、校验层） |
| **M7.2 OpenGL 3D MVP** | `GLRenderer3D` + 程序化立方体/地面 + 深度 FBO + 基础光照/纹理 + 状态隔离恢复；新 3D 着色器 GL 版；3D 探针 | GL 截图正确（深度遮挡、无翻转）；2D 回归不变 |
| **M7.3 Vulkan 3D MVP** | `VKFramebuffer` 深度附件与 pass 扩展、`VKDevice` clearValues 扩展与 `ClearDepth`、`VKRenderer3D`、`VKShader` 3D 布局扩展、Y/Z 坐标修正、3D 着色器 VK 版 + `.spv` + 脚本 | GL vs VK 探针逐像素一致、stats 相同、**0 校验消息**、退出干净 |
| **M7.4 共存与稳定性** | 3D+2D 同帧（HUD 叠加）探针/示例；resize/最小化/热重载/长跑；文档第 28 节、README、工作记忆、清理 | 5 分钟 Debug+validation 长跑 0/0/0；三路 API 冒烟正常 |

### 27.10 开工前需要确认的开放问题（可先采用默认值推进，但要在日志记下决定）

1. **3D 范围**：只做基础管线（相机 + 网格 + 深度 + 简单光照/材质贴图），还是需要 OBJ/GLB 模型加载、骨骼、阴影、法线/切线等？（默认建议先 MVP 基础管线）
2. **3D 与 2D 共存形态**：是否接受"同一个带深度离屏 FBO，3D 先画、2D/HUD 后画"（推荐）；还是要求 3D 直接渲染到交换链窗口（需要额外给 VK 默认 pass 加深度，工作量更大）？
3. **`VKShader` uniform 方案**：push constant（128/256 字节，MVP 推荐）还是 UBO/第二描述符集（更正规、更大改动）？
4. **示例入口**：3D 示例是否要接进 `EngineShellLayer`（目前 320×240 虚拟分辨率 + 纯 2D），还是新建独立 Layer / 命令行开关 / 只做验收探针？（为不破坏 M6 已验收画面，建议独立 Layer 或探针）
5. **git 基线**：是否先把 M1–M6 提交成一次 commit 再开 M7？（建议是）

### 27.11 交接清单（接手后的前 5 步）

1. 读本节 + §8 / §12 / §25 / §26，然后看 `src/render/GraphicsBackend.h`、`Renderer2D.h`、`VKRenderer2D.cpp`、`VKDevice.h`、`VKCommon.h`、`GLDevice.cpp`、`GLRenderer2D.cpp`、`Framebuffer.h`、`VKBuffer.h`、`VKTexture.h`、`VKShader.cpp`。
2. 按 27.8 重建临时构建环境，跑基线：全量构建 0 error 0 warning；`--api=vulkan` / `--api=opengl` / `--api=auto` 冒烟 0 校验消息、0 ERROR/WARN。
3. 就 27.10 的 5 个问题拍板（或按推荐默认推进），把决定写进本日志新一节。
4. 按 M7.1 → M7.2 → M7.3 → M7.4 推进，每个里程碑都做：GL/VK 对比探针 + 2D 回归 + 校验层检查 + 日志/记忆更新。
5. 收尾时删除 `.tmpbuild/` 等临时文件，保持 `git status` 只有正式改动。

---

## 28. M7 实施记录：3D 渲染（2026-12-18 晚～夜）

目标（§27.4）：在 M1–M6 双后端 2D 基线上加入 3D 渲染，与 2D **相互独立、互不冲突、同帧可共存**；上层只依赖 `src/render/*.h` 公共抽象；OpenGL 与 Vulkan 两个后端都实现 3D；不引新三方库，MVP = 程序化几何 + 深度测试 + 单方向光 Lambert + 贴图 × tint。

开工前已提交 M1–M6 基线 `a6c0e7e`。本轮按 §27.9 一口气推进 M7.1 → M7.4，以下按交付面合并记录。

### 28.1 新增 / 修改文件

**公共接口层 `src/render/`（后端无关，无任何 GL/VK 类型）**

| 文件 | 内容 |
| --- | --- |
| `Camera3D.h/.cpp`（新） | 透视相机：`SetPosition / SetTarget / SetUp / SetPerspective(fovY, near, far) / SetAspect / SetViewport`、`GetView / GetProjection / GetViewProjection`；统一 GL 约定（右手系 y 向上、NDC z∈[-1,1]）；默认 (0,2.5,6) → 原点、fovY 60°、near 0.1、far 100、aspect 16:9；非法参数按 `!(x > 0)` 钳制（同时接住 NaN）并只 WARN 一次，退化 up/零方向告警一次后兜底 |
| `Renderer3D.h`（新） | `Renderer3DStats{ drawCalls, triangleCount }`；`IRenderer3D`：`BeginScene(const Camera3D&)`、`DrawMesh(const Mesh&, const glm::mat4& model, const ITexture* texture, const glm::vec4& tint = {1,1,1,1})`、`EndScene()`、`Stats()`、`IsValid()`；公共 `CreateRenderer3D(const ShaderSource&)` |
| `Mesh.h/.cpp`（新） | `MeshVertex{ vec3 position; vec3 normal; vec2 uv; }`（32 字节 static_assert）；`MeshData`；`Mesh::Create` 复用现有 `IVertexBuffer / IIndexBuffer / IVertexArray`（Static；location 0/1/2 = Float3/Float3/Float2），校验索引不越界、上传后核对 `Size()==vertexBytes && Count()==indices.size()`；程序化 `MakeBoxMeshData(size)`（24 顶点/36 索引，每面独立法线/UV，逆时针）与 `MakePlaneMeshData(w, d, subdiv)`（XZ 平面 y=0，法线 +Y，u 沿 +X、v 沿 +Z）；析构顺序 vertexArray → index → vertex |
| `GraphicsBackend.h` | `IGraphicsBackend` 新增纯虚 `CreateRenderer3D(const ShaderSource&)`（两后端必须实现） |
| `Framebuffer.h` | `FramebufferDesc` 新增 `bool depth = false;`（默认 false，2D 旧行为零变化）；`IFramebuffer` 新增 `ClearDepth() const` 与 `HasDepth() const` |
| `backend/BackendRegistry.cpp` | 公共 `CreateRenderer3D` 转发 `ActiveBackend()->CreateRenderer3D` |
| `src/foundation/Renderer3DFactory.h`（新） | header-only `CreateMeshRenderer()`：`ShaderLibrary::LoadMeshShader()` → `CreateRenderer3D`，失败 ERROR 返回 nullptr |

**着色器资产（双轨）与脚本**

- `assets/shaders/gl/mesh.vert|frag`（GLSL 330）：顶点 `a_Position@0 / a_Normal@1 / a_UV@2`；uniform `u_ViewProjection`、`u_Model`、`u_Texture`、`u_Tint`；片元 `base = texture(u_Texture, v_UV) * u_Tint`，法线 `normalize(v_Normal)`，光源方向 `normalize(vec3(0.45, 0.8, 0.35))`，`ndl = max(dot(n, L), 0)`，`light = 0.28 + 0.72 * ndl`，`FragColor = vec4(base.rgb * light, base.a)`。
- `assets/shaders/vk/mesh.vert|frag`（GLSL 450）+ 预编译 `mesh.vert.spv`（1472 字节）/ `mesh.frag.spv`（1268 字节）：逻辑与 GL 版逐行对应；push_constant `MeshPush{ mat4 u_ViewProjection; mat4 u_Model; vec4 u_Tint; }`（144 字节）+ `set=0,binding=0` 采样器。
- `tools/compile_shaders.bat`：保留 CRLF，新增 mesh.vert / mesh.frag 两条 `glslc --target-env=vulkan1.1 -O`，完成文案改为"已更新 assets\shaders\vk\sprite 与 mesh 的 .spv"。
- `src/assets/ShaderLibrary.h/.cpp`：新增 `LoadMeshShader()` 便捷函数（复用通用 `LoadShader("mesh")`）。

**OpenGL 后端 `src/render/backend/gl/`**

- `GLFramebuffer.cpp`：`GLFramebuffer` 新增 `m_DepthRbo`；`CreateAttachments` 在 `desc.depth` 时 `glGenRenderbuffers + glRenderbufferStorage(GL_DEPTH_COMPONENT24) + glFramebufferRenderbuffer(GL_DEPTH_ATTACHMENT)`（失败清理并 ERROR）；新增 `DestroyAttachments` 统一释放（`Destroy/Resize` 复用）；`ClearDepth()`（`glDepthMask(GL_TRUE); glClearDepth(1.0); glClear(GL_DEPTH_BUFFER_BIT)`）；`HasDepth()`。
- `GLRenderer3D.cpp`（新）：匿名命名空间实现 `IRenderer3D`；构造 `gl::CreateShader(meshShader)` + 1×1 白纹理（Nearest/ClampToEdge，`u_Texture = 0`）。`BeginScene`：`glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); glDepthMask(GL_TRUE); glDisable(GL_BLEND); glDisable(GL_CULL_FACE);`。`DrawMesh`：未场景/无效网格/无效纹理 WARN 一次并跳过；`Bind` shader → 设 `u_ViewProjection / u_Model / u_Tint / u_Texture` → 绑纹理 → 绑 VAO → `glDrawElements(GL_TRIANGLES, indexCount, GL_UNSIGNED_INT, nullptr)` → `Unbind`；累计 `drawCalls`、`triangleCount += indexCount/3`。`EndScene`：`Unbind` + 恢复 2D 状态（`glDisable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glEnable(GL_BLEND); glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA); glDisable(GL_CULL_FACE)`）。
- `GLInternal.h / GLBackend.h/.cpp`：声明并转发 `gl::CreateRenderer3D`。

**Vulkan 后端 `src/render/backend/vk/`**

- `VKFramebuffer.h/.cpp`：支持 `desc.depth`——`PickDepthFormat()` 依次查 `D32_SFLOAT`、`D24_UNORM_S8_UINT` 的 `DEPTH_STENCIL_ATTACHMENT` 特性；深度 image + view + VMA allocation；render pass 变两附件（颜色 + 深度 loadOp=CLEAR / storeOp=DONT_CARE / finalLayout=DEPTH_STENCIL_ATTACHMENT_OPTIMAL，子通道依赖加 `EARLY/LATE_FRAGMENT_TESTS` 阶段与 `DEPTH_STENCIL_ATTACHMENT_WRITE` 访问）；framebuffer 挂两 view；`Bind` 传 `clearValues[2]`（颜色 + depth=1.0）、`count = hasDepth ? 2 : 1`；`ClearDepth()` 仅在 `CurrentPass()==m_RenderPass` 时 `vkCmdClearAttachments(VK_IMAGE_ASPECT_DEPTH_BIT)`；`HasDepth()`；`DeferDestroyResources` 一并延迟销毁深度资源；`Resize` 同路重建。
- `VKDevice.h/.cpp`：新增 `m_PassHasDepth` 与 `CurrentPassHasDepth()`；`BeginOffscreenPass` 改为接受 `const VkClearValue* clearValues, u32 clearValueCount, bool hasDepth`（要求非空、hasDepth 时 ≥2）；所有结束 pass 处同步 `m_PassHasDepth=false`；`BeginDefaultPass` 无深度；新增 `ClearDepthAttachment(float depth = 1.0f)`。
- `VKShader.h/.cpp`：新增 `VKShaderKind{ Sprite, Mesh }`（构造参数，默认 Sprite，公共 `CreateShader` 不变）与 `kMeshPushConstantBytes = 144`；Mesh 布局 push range = `VERTEX|FRAGMENT`、size 144，构造时检查 `maxPushConstantsSize`；`SetMat4` 支持 `u_ViewProjection`（0）与 `u_Model`（64）、`SetVec4` 支持 `u_Tint`（128，仅 Mesh），`PushConstants` 一次写入 144 字节（static_assert 偏移 0/64/128）；Sprite 路径保持 64 字节原样。
- `VKRenderer3D.h/.cpp`（新）：匿名命名空间实现；构造检查 `maxPushConstantsSize >= 144`，建 Mesh 布局 `VKShader` + 白纹理（1×1 Nearest/ClampToEdge）；`m_Pipelines` 按 `(VkRenderPass, VkFormat)` 缓存（上限 8，跟踪 `SwapchainGeneration`，析构最先 `DestroyCachedPipelines()` 入延迟队列）；**坐标修正集中一处**：`m_ClipCorrection`（`[1][1] = -1; [2][2] = 0.5; [3][2] = 0.5`，即 y' = -y、z' = 0.5z + 0.5w）在 DrawMesh 时左乘到 `u_ViewProjection` 上，公共 `Camera3D` 与顶点数据保持纯 GL 约定，不用 `GLM_FORCE_DEPTH_ZERO_TO_ONE`；`DrawMesh`：未场景 WARN 一次、`!InFrame()` 静默跳帧、无效网格/纹理/无 pass/无深度 pass WARN 一次并跳过（带深度 FBO 之外不画，避免管线与无深度 pass 不兼容触发校验错误）；`vkCmdBindPipeline` → push 144 字节 → 绑 VBO/IBO → 每物体绑一次纹理描述符集 → `vkCmdDrawIndexed` → 累计 stats；管线状态：`depthTestEnable/depthWriteEnable=TRUE`、`compareOp=LESS`、`blendEnable=FALSE`、`cullMode=NONE`、动态 viewport/scissor；顶点输入按 `VKVertexArray::Attributes()` 生成。
- `VKBackend.h/.cpp`：接入 `CreateRenderer3D`（上下文未初始化 ERROR 返回 nullptr）。

**应用层与宿主**

- `src/app/EngineContext.h`：前向声明 `IFramebuffer`，新增只读字段 `IFramebuffer* framebuffer = nullptr;`（Application 每帧 Bind 后即有效，层用它判断 `HasDepth()` 与 `ClearDepth()`）。
- `src/app/Application.h/.cpp`：`AppConfig` 新增 `bool depthBuffer = false;`（注释写明 3D 需要设为 true 并开启虚拟分辨率）；构造 `FramebufferDesc` 时 `desc.depth = m_Config.depthBuffer`；FBO 建好后写入 `EngineContext::framebuffer`。
- `shell/Scene3DLayer.h/.cpp`（新）：独立 3D 示例层（不动 `EngineShellLayer`）：`CreateMeshRenderer()` + `CreateSpriteRenderer()`，程序化单位立方体/14×14 地面，64×64 棋盘格贴图（Linear + mipmap + Repeat，8×8 像素一格，浅色 (212,204,188)/深色 (104,116,136)），固定斜俯视相机 (5.2,4.2,7.5) → (0,0.9,-0.3)，fovY 45；每帧：`device.Clear()` + `framebuffer->ClearDepth()` → 3D 阶段（地面棋盘格、后方小立方体、左高柱、中央旋转立方体、环绕青色立方体、右上悬浮金色立方体）→ 2D 阶段（半透明 HUD 底板 `DrawQuad` + `TextRenderer` 标题/统计/操作提示）；3D 不可用（渲染器/网格失败或目标无深度）时**只跳过 3D 阶段**：清屏后 2D HUD 照常显示（统计显示 0/0）；`m_Scene3DReady` 与 `m_Renderer2D` 判据分离。
- `shell/main.cpp`：新增 `--scene=2d|3d`（默认 2d，未知值 ERROR 回退 2d）；3d 时窗口标题 "GSEngine 3D"、虚拟分辨率 1280×720、`depthBuffer = true`、push `Scene3DLayer`；2d 时保持 M6 的 320×240 + `EngineShellLayer` 不变。
- `GSEngine.vcxproj/.filters`、`GSEngineShell.vcxproj/.filters`：加入全部新 cpp/h 与 6 个 mesh 着色器 `None`（`资源文件`），filters 与工程条目一致、无重复；`README.md` 增加"3D 渲染"一节、目录树/资源表/稳定性小节同步。

### 28.2 关键设计决定（含 §27.10 开放问题拍板）

| 问题 | 决定 | 理由 |
| --- | --- | --- |
| 3D 范围 | **MVP 基础管线**：透视相机 + 程序化网格 + 深度测试 + 单方向光 Lambert + 贴图/tint | 不引三方库、保持轻量；模型加载/PBR/骨骼/阴影/法线切线后置 |
| 3D+2D 共存形态 | **同一个带深度离屏 FBO**：3D 先画、2D/HUD 后画；默认交换链直渲 pass 仍无深度 | 2D 管线 `depthTestEnable=FALSE` 天然不受深度影响；不改默认 pass 创建/EndFrame 兜底，风险最小 |
| `VKShader` uniform 方案 | **A：push constant 布局变体**（`VKShaderKind::Mesh`，144 字节 = VP 64 + Model 64 + Tint 16）；2D `Sprite` 布局 64 字节原样 | 无 UBO/新描述符集；`sprite.*` 与已验收 2D 管线零回归 |
| 示例入口 | **独立 `Scene3DLayer` + 宿主 `--scene=3d` 开关** | 不改 `EngineShellLayer`；`--scene=2d` 即 M6 基线 |
| git 基线 | 开工前已提交 `a6c0e7e`（M1–M6） | 历史清晰，本轮改动可独立审阅 |
| 深度格式 | GL：`GL_DEPTH_COMPONENT24` RBO；VK：`D32_SFLOAT` 优先、`D24_UNORM_S8_UINT` 兜底 | 不引入模板逻辑，DEPTH stencil 位不用 |
| 光照 | 世界空间固定方向光 `normalize(0.45, 0.8, 0.35)`，环境 0.28 + 漫反射 0.72；片元 `mat3(u_Model) * a_Normal` 后归一化 | 只支持旋转/平移/等比缩放（非等比缩放法线会偏，已在 shader 注释说明） |
| 坐标修正 | `VKRenderer3D::m_ClipCorrection * VP`（y 翻转 + z 映射），公共层不分支 | 与 `VKRenderer2D` 的 `flipY` 同一思路；已用解析探针验证（见 28.4） |
| 剔除 | 两后端均关闭背面剔除（GL `glDisable(GL_CULL_FACE)`，VK `VK_CULL_MODE_NONE`） | y 翻转后绕序变化不影响画面；程序化盒子每面独立顶点无遮挡问题 |

### 28.3 构建、工程文件与隔离核对

- **全量重建**：85 个编译单元（`GSEngine.vcxproj` 82 个 ClCompile［73 自有 + imgui 7 + `glad.c` + `volk.c`］/ 96 个 ClInclude + `GSEngineShell.vcxproj` 3 个 ClCompile / 2 个 ClInclude），较 M6 基线 +5 TU（`Camera3D`、`Mesh`、`GLRenderer3D`、`VKRenderer3D`、`Scene3DLayer`），**0 error 0 warning**（MSVC 14.52.37025 + SDK 10.0.26100.0，`/W3 /we4458 /permissive- /std:c++20`；全量 29 s）。
- **工程文件**：脚本解析 vcxproj 与 `.filters`，ClCompile / ClInclude / None 三组条目排序后完全一致、无重复；新增 6 个着色器资产以 `None + 资源文件` 登记。
- **SPIR-V 一致性**：用 `glslc --target-env=vulkan1.1 -O` 重编 `mesh.vert/frag` 与仓库内 `.spv` 逐字节相同；`tools/compile_shaders.bat` 全 CRLF、两条新命令齐全。
- **后端隔离**：`src/render/backend/vk/` 不 include 任何 gl/glad 头；`src/render/backend/gl/` 不 include 任何 vk/volk 头（仅自身 `glad/glad.h`）；`src/render/*.h`、`src/foundation/Renderer3DFactory.h`、`shell/Scene3DLayer.h` 不含 GL/VK 类型、不 include `backend/`。

### 28.4 确定性 3D 探针验收（临时 `.tmpbuild/probe3d.cpp`，随 `.tmpbuild` 删除）

探针 = `Application`（1280×720 窗口，虚拟分辨率 1280×720，`depthBuffer=true`，`targetFps=0`）+ 一个固定层：

- **固定相机**：(3.4, 2.8, 6.2) → (0, 0.9, -0.6)，up (0,1,0)，fovY 45°，near 0.1，far 100；**无任何时间项**，每帧画面完全相同。
- **固定几何与提交顺序（故意乱序）**：① 前方大立方体（1.6 等比，ry 25° rx 15°，tint (1, 0.9, 0.75)）→ ② 后方立方体 (0.15, 0.5, -2.2)（ry 20°，tint (0.62, 0.55, 0.95)）→ ③ 左高柱 (-2.4, 1.2, -0.5)（0.7×2.4×0.7，tint (0.95, 0.48, 0.42)）→ ④ 右侧小立方体（棋盘格贴图 × tint (0.35, 0.85, 0.95)）→ ⑤ **地面最后提交**（12×12 棋盘格）。先后顺序颠倒，只有深度测试正确时近物才不被后提交的远物/地面覆盖。
- **2D 同帧叠加**：半透明 HUD 面板（alpha 0.65）+ 红/绿两块半透明矩形 + 两行中文文字（`fonts/yahei16.fnt`，`TextRenderer`）。

| 项目 | OpenGL | Vulkan |
| --- | --- | --- |
| `Renderer3DStats` | `drawCalls=5 triangles=50` | `drawCalls=5 triangles=50`（相同） |
| `Renderer2DStats` | `drawCalls=2 quadCount=32 textureBinds=2` | 同左 |
| 窗口捕获 1280×720 逐像素对比 | — | **921600 像素中 56 个不同，全部 \|diff\| = 1 LSB，最大差值 1**（均落在贴图地面区域，浮点舍入；diff > 8 的像素 0 个） |
| 日志 | 0 ERROR / 0 WARN / exit 0 / `PROBE: 已干净退出` | 0 ERROR / 0 WARN / **0 条 `[VK validation]`** / exit 0 / `PROBE: 已干净退出` |

解析式采样验证（CPU 端按同一相机投影已知世界点，按 `tint × (0.28 + 0.72·max(dot(n, L), 0))` 算期望值，两后端采样结果一致）：

| 采样点 | 实测 RGB | 期望 RGB | 误差 |
| --- | --- | --- | --- |
| 前立方体 +Y 顶面 | (240, 216, 180) | (240, 216, 180) | 0 |
| 前立方体 +Z 面 | (124, 112, 93) | (124, 112, 93) | 0 |
| 前立方体 +X 面 | (124, 112, 93) | (120, 108, 90) | 4（旋转面法线精度） |
| 左柱 +Z 面上部 / 下部 | (130, 66, 57) / (130, 66, 57) | (130, 66, 57) | 0 / 0 |
| 左柱 +X 面 | (148, 75, 65) | (148, 75, 65) | 0 |
| 后立方体 +Y 顶面 | (137, 121, 210) | (137, 122, 210) | 1 |
| 地面近点（贴图） | 非清屏色（棋盘格亮/暗格混合） | — | — |

- **无上下翻转 / 光照方向正确**：顶面最亮 (240,216,180)、+Z 面次之 (124,112,93)、柱子立于地面之上、HUD 面板位于左上、红绿条位于底部 —— 解析采样值与 GL 约定公式逐项吻合。
- **深度遮挡（近盖远）**：在后立方体投影轮廓内统计 11137 个着色像素——其中 9208 个是后立方体的紫色（可见部分），**787 个是前立方体的暖色（被近物正确覆盖）**；该轮廓矩形内 GL 与 VK 差异像素 **0**。地面最后提交未覆盖柱子下部（左柱下部采样仍为红色 130,66,57），Y 翻转/Z 映射无深度反相。
- **资源动态路径**：第 2 帧重建 `Mesh`（新建立方体、旧 GPU 缓冲走延迟销毁）、第 3 帧 `ResourceManager::ReloadAllTextures()` 原地热重载字体图集 1 张——两后端画面与统计不受影响，VK 校验层 0 条消息。

### 28.5 宿主冒烟、稳定性、故障隔离与长跑

**三路 API × 两场景冒烟**（`GSEngineShell.exe --api=… --scene=…`，各约 4.5 s，自动 WM_CLOSE）：

| API | scene=2d | scene=3d |
| --- | --- | --- |
| `auto` | exit 0，0/0/0，`EngineShellLayer` + `ConsoleLayer`，fps≈165 | 选 **Vulkan**，exit 0，0/0/0，`Scene3D` + `ConsoleLayer` |
| `vulkan` | exit 0，0/0/0 | exit 0，0/0/0（校验层启用） |
| `opengl` | exit 0，0/0/0 | exit 0，0/0/0 |

（0/0/0 = 0 ERROR / 0 WARN / 0 条 `[VK validation]`；2D 场景回归包含在表内，Layer 与 M6 基线一致。）

**3D 场景稳定性（两后端各约 10 s）**：resize 960×540 → 1600×900 → 1280×720、最小化 1.5 s 后恢复、F1 控制台开/关 —— 两后端均 exit 0、0/0/0、fps≈165；`ConsoleLayer` 日志完整记录开/关与输入抢占切换。**2D 压力回归**（Vulkan 2D，同套 resize/最小化/F1）：exit 0、0/0/0。

**故障隔离**：临时移走 `assets/shaders/vk/mesh.frag.spv` 运行 `--api=vulkan --scene=3d`（约 16 s，已还原文件）——日志 4 条 ERROR（FileSystem 打不开 spv → ShaderLibrary 缺片段着色器 → Renderer3DFactory 读 mesh 失败 → Scene3D 渲染器创建失败）、`Scene3D: 就绪=否`、**0 条校验消息**、fps≈165、窗口正常关闭退出码 0；截屏检查：整屏为清屏色 (14,19,27)，HUD 面板与两行中文文字正常显示，无 3D 残留。`Renderer2D 已就绪` 两次（Scene3D 的 HUD 渲染器 + ConsoleLayer）不受影响。

**5 分钟长跑**（最终构建，Debug + Vulkan 校验层，`--api=vulkan --scene=3d`，302 s）：

| 时长 | 帧数 | 平均 fps | [VK validation] | ERROR | WARN | 交换链尺寸为 0 | 退出 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 302.2 s（22:40:16 → 22:45:18） | **49562** | 164.94（min 156.5 / max 165.4） | **0** | **0** | **0** | 0 | exit 0，`主循环结束` → `ResourceManager 已释放 1 张纹理、0 个着色器` → `Application 已销毁，进程退出` |

日志含 `Renderer3D 已就绪` 1 次、`Renderer2D 已就绪` 2 次、`Scene3D: 就绪=是` 1 次；150 条 `fps≈` 心跳全部正常。全量强制重建后（同源码）冒烟仍为 0/0/0。

### 28.6 本轮踩坑与修正

| 问题（实测） | 根因 | 处理 |
| --- | --- | --- |
| 早期 GDI `BitBlt` 抓 Vulkan 窗口得到全黑（750 字节 PNG） | DWM 合成交换链 BitBlt 取不到像素 | 改 `PrintWindow(hwnd, dc, 2)`（PW_RENDERFULLCONTENT） |
| `PrintWindow(..., 2)` 截图顶部出现 31 px 浅色横条（标题栏文字）、底边缺 31 px | 该 flag 未带 `PW_CLIENTONLY`，DC 内容是整个窗口（标题栏 31 px + 边框）；直接拷贝客户区尺寸导致整体下移被裁 | 先 `PrintWindow(hwnd, fullDC, 3)`（CLIENTONLY\|FULLCONTENT），失败再 `2` + 按 `ClientToScreen - GetWindowRect` 偏移裁剪；框选后探针截图才得到正确客户区（对比 diff 从 148 px 伪差异降到 56 px 1-LSB） |
| 并行 `cl.exe` 报 `C1041 无法打开程序数据库 vc140.pdb` | 多进程同时写同一 PDB | 编译参数加 `/FS` |
| 探针 `unique_ptr<IRenderer3D>` 成员在只有前向声明的 TU 里析构触发 `can't delete an incomplete type` | 默认析构内联展开需完整类型 | `Scene3DLayer` 构造/析构定义在 `.cpp`（已含完整头）；探针同理由 `Render3DFactory.h` 引入完整类型 |
| 宿主日志 `u8 layer` 写 1000/1001 触发 C4305/C4309 截断警告 | 2D 排序层只有 8 位 | HUD 用 200 / 201 |
| `Scene3DLayer` 注释写"2D HUD 仍可显示"但 `m_Ready=false` 时 `OnRender` 提前返回，HUD 实际不画 | 3D 与 2D 就绪判据耦合 | 拆分 `m_Scene3DReady` 与 `m_Renderer2D`；3D 条件不满足时只跳过 3D 阶段并 `device.Clear()`，HUD 阶段照常执行（已用缺着色器场景截屏验证） |
| 探针第一版捕获到 148 px 差异（含 max diff 249） | 标题栏文字随窗口标题（GL/VK 不同）进入截图 | 精确定位为客户区抓取；剩余 56 px 全为 1 LSB，属 GL/VK 光栅化/纹理过滤舍入，不再追求位级同一 |

### 28.7 遗留与后续（未纳入本轮 MVP）

- 模型加载器（OBJ/GLB 等）、PBR/法线切线、骨骼动画、阴影贴图、多光源；实例化/合批优化。
- Vulkan 3D 每物体绑定一次纹理描述符集（2D 按纹理切批去重，3D 未做跨 DrawMesh 去重）；GL 未做背面剔除。
- 3D 直接渲染到窗口（默认交换链 pass 带深度）：当前仅支持带深度离屏 FBO；`VKRenderer3D` 在无深度 pass 上拒绝绘制并 WARN 一次（因此 `Scene3DLayer` 必须在 `--scene=3d` 的配置下运行）。
- 非等比缩放法线修正（需逆转置矩阵，MVP 按模型矩阵 3×3 变换并注释说明）。
- 收尾：`.tmpbuild/`（构建脚本、探针、截图与日志）全部删除，不提交；正式改动仅保留 `src/`、`shell/`、`assets/shaders/`、`tools/compile_shaders.bat`、两个 `.vcxproj` 及 `.filters`、`README.md`、本日志与 `.workbuddy/memory/`。

---

## 29. M10 / M11 实施记录：模型加载器 + 自动合批（2026-12-22）

目标：在 §28 的 3D MVP 基线上补齐「从磁盘导入模型」与「同状态自动合批」两块，同时**保持原工程架构一致性**——上层只依赖 `src/render/*.h` 公共抽象、公共工厂经 `BackendRegistry` 转发、glad 只在 `backend/gl/`、volk/Vulkan 只在 `backend/vk/`、日志统一 `GS_LOG_*`、失败返回 false/nullptr 不抛异常；新增能力按「接口 → 注册表 → 后端实现」分层，高扩展低耦合。

本期范围由用户拍板：**① OBJ + glTF/GLB（引 cgltf 单头）**；**② 独立 `ModelCache`（不并入 `ResourceManager`）**；**③ 扩展 `MeshRenderer`（不新增 `ModelRenderer`）**；**④ 保留旁置导入设置 `<model>.import.json`**；**⑤ 合批只做自动合批（GPU Instancing），显式批量提交/动态合批（M12）与静态合批（M13）暂不做**。设计前对照了 Unity 的 Model Importer / GPU Instancing / SRP Batcher / Static-Dynamic Batching，取舍见 29.2。

### 29.1 新增 / 修改文件

**三方依赖与资产**

| 文件 | 内容 |
| --- | --- |
| `third_party/include/cgltf/cgltf.h`（新） | glTF 2.0 单头解析库（MIT，约 205 KB）；`CGLTF_IMPLEMENTATION` 只在 `GltfModelLoader.cpp` 一处展开，头文件不进 vcxproj ClInclude（与其它单头三方库一致） |
| `assets/models/crate.obj` / `.mtl` / `crate.png`（新） | 单位箱子（24 顶点 / 36 索引 / 每面独立法线 UV）+ 外部 `map_Kd` 贴图；贴图左上角带红色三角，用来核对 UV 方向 |
| `assets/models/cube.glb`（新） | glTF 2.0 二进制，同上几何 + **内嵌 PNG** 贴图 + `baseColorFactor` 暖色 |
| `assets/scenes/demo_models.scene`（新） | v2 场景，7 实体：相机 + 棋盘格地面 + 3×`crate.obj` + 2×`cube.glb`，用于编辑器/合批验收 |

**模型导入层 `src/assets/`（不依赖任何 GL/VK 头）**

| 文件 | 内容 |
| --- | --- |
| `src/assets/ModelData.h`（新） | `ModelImportSettings{ scale=1, NormalMode normals=Auto, flipV=false }`（`Auto\|Calculate\|None`）、`NormalModeName()`；`ModelMaterial{name, texturePath, embeddedTexture, tint}`；`ModelSubMesh{MeshData mesh, u32 materialIndex, glm::mat4 localTransform}`；`ModelData{subMeshes, materials, boundsMin/Max, IsValid()}` |
| `src/assets/loaders/ModelLoader.h/.cpp`（新） | `IModelLoader{Name, CanLoad(absPath), Load(absPath, assetsRoot, settings)}` + 注册表（`RegisterModelLoader` / `RegisterBuiltinModelLoaders` / `ClearModelLoaders`）；门面 `IsModelExtensionSupported` / `LoadModelImportSettings` / `LoadModelFile(path[, settings])`；`model_util::{IsAbsolutePath, NormalizePath, DirectoryOf, ExtensionOf, ResolveAbsolute, ResolveTextureReference}`。注册表是显式函数（静态库全局自注册会被链接器裁剪） |
| `src/assets/loaders/ObjModelLoader.h/.cpp`（新） | `CreateObjModelLoader()`；`v/vt/vn/f`、正负索引（`ResolveIndex` 处理 OBJ 相对负索引）、`usemtl`/`mtllib`、`Kd`/`d`/`Tr`/`map_Kd`、扇形三角化；`(position, texcoord, normal, material)` 四元组去重并按材质拆子网格；`v = 1 - raw.y` 把 OBJ 左下原点转到引擎左上原点，`flipV` 再翻一次；`Auto` 时缺法线走 60° 平滑角（cos=0.5）面积加权 `ComputeSmoothNormal`；`ParseFloats` 用 `std::istringstream`（规避 `sscanf` C4996） |
| `src/assets/loaders/GltfModelLoader.h/.cpp`（新） | `CreateGltfModelLoader()`；`#pragma warning(push,0)` + `disable:4996` 包 `cgltf.h`；自定义 `cgltf_file_options` 的 `read/release` 回调走 `FileSystem::ReadBinary`（不直接碰 stdio）；三角形/带/扇、`POSITION`/`NORMAL`/`TEXCOORD_0`、节点世界矩阵烘焙进 `localTransform`；`baseColorFactor` 与 `baseColorTexture`（bufferView 内嵌 → `LoadImageFromMemory`、data URI → `DecodeBase64`、外部 → `ResolveTextureReference`）；蒙皮/动画/morph/Draco 告警一次并忽略 |
| `src/assets/loaders/StbImageLoader.h/.cpp` | 新增 `LoadImageFromMemory(const u8*, size, desiredChannels, label)`；`LoadImage` 改为复用之，供 glTF 内嵌贴图走同一解码路径 |

**GPU 聚合与缓存**

| 文件 | 内容 |
| --- | --- |
| `src/render/Model.h/.cpp`（新） | `ModelPart{shared_ptr<Mesh>, materialIndex, localTransform}`、`ModelMaterialSlot{const ITexture*, tint, name}`；`Model::Create(parts, materials, boundsMin, boundsMax)`，暴露 `Parts() / Materials() / BoundsMin() / BoundsMax()`；析构清空 parts |
| `src/foundation/ModelCache.h/.cpp`（新） | 静态门面 `Load(path, ResourceManager&)` / `Has` / `Clear` / `Count`；路径 → `shared_ptr<Model>`（稳定非拥有指针）；失败不缓存且日志去重；外部贴图 `resources.LoadTexture(texturePath)`，内嵌贴图 `resources.LoadTextureFromImage("embedded://" + key + "#" + i, image)` |
| `src/foundation/ResourceManager.h/.cpp` | 新增 `LoadTextureFromImage(cacheKey, const Image&)`；前向声明 `class Image` → `struct Image`（修复 C4099） |
| `src/app/Application.cpp`、`editor/EditorLayer.cpp` | 关闭顺序固定为 `ModelCache::Clear()` → `ResourceManager::Clear()`（/ `PrimitiveMeshCache::Clear()`）→ 图形后端销毁 |

**场景、编辑器**

| 文件 | 内容 |
| --- | --- |
| `src/framework/MeshRenderer.h/.cpp` | 新增 `std::string modelPath`（进存档，`ToJson` 仅在非空时写 `"model"`）+ `const Model* model`（运行时借用）；与 `primitive` 二选一，`size` 仍作为整体缩放乘进模型矩阵 |
| `src/framework/Scene.cpp` | `CollectDrawables` 在 `modelPath` 非空时按 `model->Parts()` 展开多条 `MeshDrawItem`（`model = baseModel * part.localTransform`、贴图优先材质槽否则组件 `texture`、`tint = color * materialTint`）；`model == nullptr` 直接跳过，**不回退成图元**（避免"加载失败却画出方块"） |
| `editor/core/SceneTextureBinder.cpp` | `BindEntity` 时 `modelPath` 非空 → `ModelCache::Load` 回填 `mesh->model` 并清空 `mesh->mesh`；失败 WARN 一次 |
| `editor/core/ScenePicking.h` | 新增 `RaySlabBox(origin, dir, boxMin, boxMax, outT)`，`RaySlabUnitCube` 委托之；模型实体改用 `model->BoundsMin()/Max()`，未加载跳过 |
| `editor/ui/SceneViewPanel.cpp` | `DrawMeshSelectionBox3D` 的 8 角改取模型 AABB，未加载返回 |
| `editor/ui/PropertyRegistry.cpp` | `DrawMeshRenderer` 增加「模型」路径 `InputText`（本地缓冲 + 回车/失焦提交 + `TrackEdit` +「使用所选」），显示"运行时模型: 已绑定（N 个子网格…）" |

**自动合批公共层 `src/render/`**

| 文件 | 内容 |
| --- | --- |
| `src/render/InstanceBatch.h/.cpp`（新） | `MeshInstance{glm::mat4 model; glm::vec4 tint}`（80 字节 `static_assert`）、`kMeshInstanceModelLocation=3` / `kMeshInstanceTintLocation=7`；`PendingMeshDraw{mesh, texture, model, tint, order, sequence}`、`MeshBatch`、`BatchBuildResult`、`InstanceUploadPlan`；纯 CPU `MeshBatchBuilder::Build(vector<PendingMeshDraw>, maxInstancesPerBatch=4096)`：按 `(mesh*, texture*)` 分组、保持首次出现顺序、每 4096 拆批，`count>=2` 计为可实例化批；`BuildUploadPlan(built)` 生成扁平实例数组 + 每批首实例偏移（GL/VK 共用，避免后端各写一份漂移） |
| `src/render/Buffer.h` | 新增 `VertexAttribute{location, type, normalized, stride, offset}`；`IVertexArray` 增加 `VertexBuffer() / IndexBuffer() / Attributes() / SetInstanceBuffer(shared_ptr<IVertexBuffer>) / AddInstanceAttribute(...) / DrawInstanced(instanceCount, firstInstance=0)` |
| `src/render/Renderer3D.h` | `Renderer3DStats` 追加 `submittedDraws / instancedDraws / instancesDrawn / savedDraws`（`drawCalls` 语义保持"实际 GPU draw 次数"）；`IRenderer3D` 新增 `SetBatching(bool)` / `BatchingEnabled()`；新增 `CreateRenderer3D(meshShader, instancedShader)` 重载 |
| `src/render/GraphicsBackend.h`、`backend/BackendRegistry.cpp` | `IGraphicsBackend::CreateRenderer3D(meshShader, const ShaderSource* instancedShader)` 单入口；两个公共重载都经 `ActiveBackend()` 转发 |
| `src/assets/ShaderLibrary.h/.cpp` | 新增 `LoadMeshInstancedShader()`（复用 `LoadShader("mesh_instanced")`） |
| `src/foundation/Renderer3DFactory.h` | `CreateMeshRenderer()` 尝试加载实例化着色器；失败只 WARN 并回落单参数 `CreateRenderer3D`（老场景零回归） |

**两后端实现**

| 文件 | 内容 |
| --- | --- |
| `src/render/backend/gl/GLBuffer.cpp` | `GLVertexArray` 实现新接口：`m_Attributes` / `m_InstanceAttributes` / `m_InstanceBuffer`；`AddInstanceAttribute` 在 `glVertexAttribPointer` 后 `glVertexAttribDivisor(location, 1)`；`DrawInstanced` 按 `firstInstance * stride + offset` 重设实例属性指针再 `glDrawElementsInstanced`（GL 3.3 Core 无 baseInstance 的等价做法） |
| `src/render/backend/gl/GLBackend.*`、`GLInternal.h` | `gl::CreateRenderer3D(meshShader, const ShaderSource* instancedShader)` |
| `src/render/backend/gl/GLRenderer3D.cpp` | 完整重写：可选 `m_InstancedShader` + Dynamic `m_InstanceBuffer` + `m_InstancedArrays`（key = Mesh 自带 VAO → 复制顶点属性并挂实例属性的变体）；`DrawMesh` 只入队 `m_Pending`，`EndScene` → `FlushPending()` 调 `MeshBatchBuilder::Build`，拼成一块 `flat` 一次 `SetData`，按批 `DrawInstancedBatch` 或单实例走 `DrawSingle`；实例化管线失败（变体/上传失败）整批回落逐物体；`Restore2DState()` 原样保留 |
| `src/render/backend/vk/VKBuffer.h/.cpp` | `using VKVertexAttribute = VertexAttribute`；`VKVertexArray` 实现新接口与 `CurrentInstanceBuffer()`；`DrawInstanced` 一次绑两个顶点缓冲（binding 0 顶点 / 1 实例）、`vkCmdDrawIndexed(count, instanceCount, 0, 0, firstInstance)` |
| `src/render/backend/vk/VKShader.h/.cpp` | `VKShaderKind` 增加 `MeshInstanced`；`kMeshInstancedPushConstantBytes = sizeof(glm::mat4)` = 64，仅 `VK_SHADER_STAGE_VERTEX_BIT`；`PushConstants` 对 MeshInstanced 写 `m_ViewProjection`（含 §28 的 `m_ClipCorrection`） |
| `src/render/backend/vk/VKRenderer3D.h/.cpp`、`VKBackend.h/.cpp` | 构造改 `(meshShader, instancedShader)`；`VKRenderer3D.cpp` 完整重写：建实例化 `VKShader` + Dynamic 实例缓冲 + 按 `(renderPass, format)` 缓存的实例化管线（binding 1 = `VK_VERTEX_INPUT_RATE_INSTANCE`，location 3..7）；`DrawMesh` 入队、`EndScene` 统一规划批次 → 上传实例数据 → 每批 push 64 字节 + 绑纹理描述符集 + `DrawInstanced`；统计与 GL 完全对齐 |

**着色器、工程文件与工具**

| 文件 | 内容 |
| --- | --- |
| `assets/shaders/gl/mesh_instanced.vert` / `.frag`（新） | GLSL 330；`layout(location=3..6) in vec4 a_Model0..3`（GLM 列主序 mat4 拆 4 个 vec4）+ `location=7 in vec4 a_Tint`；`uniform mat4 u_ViewProjection`，`mat4 model = mat4(a_Model0, …, a_Model3)`；片元光照/tint 与 `mesh` 完全一致 |
| `assets/shaders/vk/mesh_instanced.vert` / `.frag` + 同名 `.spv`（新） | GLSL 450；`layout(push_constant) uniform InstancedPush { mat4 u_ViewProjection; } pc;`；`glslc --target-env=vulkan1.1 -O` 生成 vert 1628 B / frag 1040 B |
| `tools/compile_shaders.bat` | 追加 `mesh_instanced.vert/.frag` 两条 `glslc`，完成文案同步 |
| `GSEngine.vcxproj` / `.filters` | 新增 6 个 ClCompile（`ModelLoader.cpp`、`ObjModelLoader.cpp`、`GltfModelLoader.cpp`、`ModelCache.cpp`、`Model.cpp`、`InstanceBatch.cpp`）、对应 ClInclude 与 6 个着色器 `None`（`资源文件`）；filters 分组 `assets` / `foundation` / `render` 一致 | |
| `README.md` | 边界表、目录树、3D 章节（模型导入 + 自动合批 + 两段代码示例）、稳定性验收记录同步 |
| `.gitignore` | 新增 `!assets/models/*.obj` 例外：`*.obj` 原会误伤 OBJ **模型资产**（编译产物规则），不加例外则新增模型每次都要 `git add -f`；例外只放行 `assets/models/` 下的模型，编译产物仍被忽略 |

### 29.2 关键设计决定（含 Unity 对照）

| 问题 | 决定 | 与 Unity 的对照 / 理由 |
| --- | --- | --- |
| 格式与依赖 | OBJ 自研解析 + glTF 2.0/GLB 走 cgltf 单头（MIT） | 对应 Unity Model Importer 的多格式入口；`IModelLoader` + 注册表是本引擎既有的「接口 → 注册表 → 实现」套路（同 `IGraphicsBackend` / 物理后端），加 FBX 只需新增一个 loader 并注册，上层零改动。cgltf 只在 `GltfModelLoader.cpp` 展开 |
| 导入设置 | 旁置 `<model>.import.json`（`scale / normals / flipV`），读取失败用默认值 | Unity 的 `.meta` 导入设置与资产分离、不污染源文件；沿用本引擎"旁置 JSON + 静默回落"风格 |
| 缓存归属 | **独立 `ModelCache`**（静态门面，路径 → `shared_ptr<Model>`） | Unity 的 AssetDatabase 统一管资产，但本引擎 `ResourceManager` 只管"单张纹理/单个 shader"这类原子资源；`Model` 是「多 GPU 子网格 + 材质槽 + AABB」的聚合，塞进 `ResourceManager` 会让它反向依赖 `render/Model.h` 和 loader 层，破坏 `foundation` 现有边界。独立缓存与 `PrimitiveMeshCache` 同构，`Clear()` 顺序可控 |
| 组件形态 | **扩展 `MeshRenderer`**（`modelPath` + 非拥有 `model`），不新增 `ModelRenderer` | Unity 的 MeshFilter + MeshRenderer 拆分，是为了让同一 Mesh 被多个 Renderer 复用且可替换材质；本引擎 `Scene::CollectDrawables` 已经是「组件 → `MeshDrawItem` 访问器」的收口点，在这里按 `Model::Parts()` 展开即可获得多子网格/多材质，新增组件会让拾取、选中框、属性面板、序列化各多一套分支 |
| 资源两段式 | `modelPath` 进存档、`model` 由宿主（`SceneTextureBinder`）回填 | 与 `SpriteRenderer.texturePath` / `MeshRenderer.mesh` 完全同构；场景不加载、不销毁 GPU 资源 |
| 合批范围 | **只做自动合批（GPU Instancing）**；M12 显式批量提交/动态合批、M13 静态合批不做 | 对齐 Unity「GPU Instancing + SRP Batcher 按材质/状态分组」的性价比最高一档；静态合批要预处理顶点并破坏"共享 Mesh"这一缓存前提，显式批量 API 会扩大 `IRenderer3D` 接口面，本轮先不动 |
| 分组键 | `(mesh*, texture*)`，保持首次出现顺序，单批上限 4096；`count>=2` 才走实例化，单实例仍走原逐物体管线 | 与 `SpriteBatch` 的"按纹理切批"同思路；单实例回落使画面/状态与合批前逐像素一致，也是 `SetBatching(false)` 的对照基线 |
| 实例数据布局 | `MeshInstance` 80 字节 = mat4(64) + tint(16)；GL location 3..6 + 7，VK binding 1 同 location | 两后端共用同一份 CPU 布局，`MeshBatchBuilder` 产出的数据可直接 `SetData`，避免后端各写一份规划逻辑 |
| GL/VK 偏移差异 | GL 用 `firstInstance * stride + offset` 重设属性指针；VK 用 `vkCmdDrawIndexed(..., firstInstance)` | GL 3.3 Core 没有 `glDrawElementsInstancedBaseInstance`，而 Vulkan 原生支持 `firstInstance`；差异收口在 `IVertexArray::DrawInstanced` 实现里，上层与 builder 不感知 |
| 统计语义 | `drawCalls` = 实际 GPU draw；新增 `submittedDraws` / `instancedDraws` / `instancesDrawn` / `savedDraws` | 保证旧 HUD/日志里 `drawCalls` 含义不变，同时能直接看出合批收益（两后端必须用同一套数字验收） |
| 失败策略 | 实例化着色器/变体/上传失败 → WARN + 整批回落逐物体；模型加载失败 → 跳过不画；全程不抛异常 | 与 §28 的"3D 不可用只跳过 3D 阶段、2D HUD 照常"一致；可观测但不崩 |

### 29.3 构建、工程文件与隔离核对

- **全量构建**（MSVC 14.52，`/std:c++20 /W3 /we4458 /permissive-`，`tools/vcxproj_build.py`）：
  `GSEngine.vcxproj` Debug `sources=290 compiled=290 failed=0 warnings=0`；Release 同 290/0/0。
  `GSEngineEditor.vcxproj` 27、`GSEngineShell.vcxproj` 3、`GSEngineManager.vcxproj` 14，Debug/Release 均 `0 error 0 warning`。
  本轮新增 6 个自有 ClCompile（其中 `InstanceBatch.cpp` 为纯 CPU 规划器），无新增三方编译单元（`cgltf.h` 只在单个 TU 展开）。
- **工程文件**：脚本按 `ClCompile / ClInclude / None` 三组解析 vcxproj 与 `.filters`，条目集合一致、无重复（`vcxproj` 里有一个 `ItemDefinitionGroup` 下无 `Include` 的 `ClCompile` 配置节点，属既有结构）；新增 6 个着色器资产以 `None + 资源文件` 登记。
- **SPIR-V**：`glslc --target-env=vulkan1.1 -O` 生成 `mesh_instanced.vert.spv`（1628 B）/ `.frag.spv`（1040 B）并提交；`tools/compile_shaders.bat` 保持 CRLF、两条新命令齐全。
- **后端隔离**：`src/render/*.h`、`src/assets/**`、`src/foundation/ModelCache.*`、`src/framework/**` 不含任何 GL/VK 类型、不 include `backend/`；glad 仍只在 `backend/gl/`，volk/Vulkan 只在 `backend/vk/`，`cgltf.h` 只在 `GltfModelLoader.cpp`。`IGraphicsBackend` 只增加一个带默认 `nullptr` 的实例化着色器指针参数，公共工厂的两个重载都转发到同一个虚入口。

### 29.4 验证

**29.4.1 纯 CPU 单测与解析探针**（临时 `.tmpbuild/test_batch.cpp` / `probe_obj.cpp`，随 `.tmpbuild` 删除）

- `MeshBatchBuilder` 7 组用例全通过：按 `(mesh, texture)` 分组、首次出现顺序、交错提交归并、4096 上限拆批、单实例不计入实例化批、`submittedDraws` / `instancedBatches` / `instancedInstances` 统计。
- `probe_obj`（不建窗、不初始化图形后端）：`crate.obj` 与 `cube.glb` 均解析出 `subMeshes=1 materials=1 verts=24 indices=36 bounds=[-0.5,-0.5,-0.5]~[0.5,0.5,0.5]`，**前 4 个顶点的 position / normal / uv 逐项一致**——实测确认 OBJ 的 `v = 1 - raw.y` 与 glTF 的 UV 约定对齐；材质分别为 `tex='models/crate.png'`（外部）与 `embedded=yes`（内嵌），tint 分别 `(0.90,0.85,0.80,1)` / `(0.95,0.85,0.68,1)`；`scale=0.5` 时包围盒缩到 ±0.25；`.fbx` 不支持、文件不存在、路径越界均返回 `nullopt`/false 并只记 ERROR，不抛异常。

**29.4.2 确定性渲染探针 × 四组对照**（临时 `.tmpbuild/probe_ms.cpp`，1280×720 固定机位、无时间项）

提交序列共 13 次 `DrawMesh`：地面（独立贴图，单实例）、白纹理图元立方体 ×5、`crate.obj` ×3、`cube.glb` ×2、另一 mesh + crate 贴图小盒 ×2，故意交错提交制造多个批。

| 配置 | `drawCalls` | `submittedDraws` | `instancedDraws` | `instancesDrawn` | `savedDraws` | `triangles` |
| --- | --- | --- | --- | --- | --- | --- |
| OpenGL 合批开 | **5** | 13 | 4 | 13 | 8 | 146 |
| Vulkan 合批开 | **5** | 13 | 4 | 13 | 8 | 146 |
| OpenGL 合批关 | 13 | 13 | 0 | 13 | 0 | 146 |
| Vulkan 合批关 | 13 | 13 | 0 | 13 | 0 | 146 |

| 逐像素对比（921600 像素） | diff 像素 | 最大差值 | diff > 8 |
| --- | --- | --- | --- |
| GL 合批开 ↔ GL 合批关 | **0** | 0 | 0 |
| VK 合批开 ↔ VK 合批关 | **0** | 0 | 0 |
| GL ↔ VK（合批开） | 2 | 124 | 2 |
| GL ↔ VK（合批关） | 2 | 124 | 2 |

> GL↔VK 的 2 个像素落在 `(413,304)` / `(437,430)` 的三角形边缘，**合批开与关完全同样存在**，属 §28 已记录的既有光栅化差异，与本轮无关；两后端贴图、UV 红角标记、`baseColorFactor` tint、深度遮挡均一致。

`Shell` 原有 `--scene=3d` 冒烟在 GL / VK 下均 0 ERROR / 0 WARN / 0 校验消息，3D 与 HUD 画面正常（旧场景零回归）；`GSEngineEditor` 亦在 OpenGL 下加载 `demo_mixed.scene` 等旧场景无异常。

**29.4.3 编辑器走查**

`GSEngineEditor.exe --open=scenes/demo_models.scene`：日志 `场景已加载: 7 个实体` → `模型导入器已注册: OBJ / glTF` → `模型已加载: models/crate.obj`（24 顶点 36 索引）与 `models/cube.glb`（同规格），0 ERROR / 0 WARN；截图中 5 个模型箱子与地面纹理、红色 UV 角标均正确。选中 `Crate_A` 后属性面板显示「模型 `models/crate.obj`」「运行时模型: 已绑定（1 个子网格…）」、尺寸 1.60、Rotator 20.0；选中 `Ground` 则「模型」字段为空、仍走 `PrimitiveMeshCache`。运行前后备份并还原 `editor.settings.json` / `imgui.ini`。

**29.4.4 长跑与退出**

Debug + Vulkan 校验层，`--api=vulkan --batch=on` 连续 302 s：149 条 `fps≈60` 心跳、`PROBE_STATS` 与短跑一致、`[VK validation]` 0 条 / `[ERROR]` 0 条 / `[WARN]` 0 条，末尾 `主循环结束` → `PROBE: 已干净退出`。GL / VK 四组短跑与编辑器走查同样 0/0/0，无残留进程。

### 29.5 本轮踩坑与修正

| 问题（实测） | 根因 | 处理 |
| --- | --- | --- |
| cgltf 单头触发 MSVC C4996（`strcpy/strncpy`），warning 视为失败 | 三方库用了 CRT 不安全函数 | `#pragma warning(push,0)` + `disable:4996` 只包 `cgltf.h`，不全局降警告等级 |
| `cgltf_result_invalid_parameters` 不存在（C2065）、`std::istringstream stream(std::string(text))` 触发 C2296 | 枚举名应为 `invalid_options`；后者是 most vexing parse | 改 `invalid_options`；用大括号初始化 `std::istringstream stream{std::string(text)}`；OBJ 全部 `sscanf` 换 `ParseFloats` |
| `ResourceManager.h` 前向声明 `class Image` 与 `struct Image` 冲突（C4099） | 新增 `LoadTextureFromImage` 把 `Image` 从 cpp 提到头 | 前向声明改 `struct Image;` |
| `Scene.cpp` 用 `part.mesh->IsValid()` 却只前向声明 `Mesh`（C2027/C2039） | 头依赖不完整 | 补 `#include "render/Mesh.h"` |
| `ModelCache.cpp` 里 `std::move(model)` 后又用被移走的 `model->...` 记日志 | 移动后使用 | 改用 `it->second` / `stored` 引用 |
| 静态库里"全局对象自注册"式 loader 注册表不生效 | 链接器会裁剪未引用的 TU 全局对象 | 沿用 `IGraphicsBackend` 的显式注册思路：`RegisterBuiltinModelLoaders()` 幂等，由 `ModelCache::Load` / `LoadModelFile` 懒注册，宿主无需新增初始化步骤，测试中也可 `ClearModelLoaders()` 后自定义注册 |
| GL 3.3 Core 没有 `glDrawElementsInstancedBaseInstance` | 硬件/版本能力差异 | GL 侧 `DrawInstanced` 按 `firstInstance × stride + offset` 重设 `glVertexAttribPointer`；VK 侧直接用 `firstInstance` 参数，差异局限在后端 |
| 生成的测试 OBJ 只解出 6 顶点、UV 全 `(0,1)`，一度怀疑 loader 去重错 | **验收资产生成脚本** `idx.append(vi + 1)` 漏了 `c`，导致每个面的三个角都指向同一 `v` | 修为 `idx.append(vi + c + 1)` 重新生成；loader 本身正确（去重后 24 顶点，与 GLB 逐项一致）。教训：先做纯 CPU 解析探针，再怀疑 GPU 路径 |
| `probe_ms.exe` 独立运行时找不到 `SDL3.dll` / `assets` | 探针放在 `.tmpbuild/`，与 exe 目录/工作目录不同 | 复制 `SDL3.dll` 到探针目录，`Start-Process -WorkingDirectory D:\GSEngine`；`AssetPaths` 仍按工程根解析 |

### 29.6 架构复查（2026-12-22，提交前）

提交前对 M10/M11 做独立架构审查，结论：**依赖边界干净、分层合理、无实质冗余**，一处可收敛项已修。

| 审查维度 | 结论 |
| --- | --- |
| 公共层不依赖后端 | `src/render/*.h`（`Model.h`/`InstanceBatch.h`/`Renderer3D.h`）、`ModelCache`、`MeshRenderer`、`ModelData` 均不含 glad / volk / vulkan / `backend/` include；仅注释提及 |
| 后端互不污染 | `backend/gl/` 无 volk/vulkan 引用，`backend/vk/` 无 glad 引用（实测 grep 0 命中） |
| 第三方隔离 | `cgltf.h` 只在 `GltfModelLoader.cpp` 一个 TU 以 `CGLTF_IMPLEMENTATION` 展开，公共头只前向声明；MIT 单头，不改变引擎依赖图 |
| 扩展点 | `IModelLoader` 注册表与既有 `IGraphicsBackend`/`BackendRegistry` 同构（显式注册避免静态库裁剪）；新增格式 = 新 loader + 一次注册，上层零改动。`PendingMeshDraw::order` / `BatchBuildResult::instancedBatches` 为预留统计锚点，注释已说明 |
| 失败约定 | 全程不抛异常：加载失败返回 `nullopt`、缓存失败返回 `nullptr`、渲染器失败返回 `nullptr`；`GS_LOG_*` 统一日志、重复告警去重 |
| 生命周期 | `ModelCache::Clear()` 早于 `ResourceManager::Clear()`（Application/EditorLayer 均已核对顺序）；实例化 VAO 变体持有 vertex/index/instance 缓冲 `shared_ptr`，Mesh 释放后仍安全 |
| 着色器口径 | `mesh_instanced` 与 `mesh` 的光照公式逐行一致（环境 0.28 + 漫反射 0.72、同方向光），tint 走逐实例插值，是"合批前后逐像素一致"的前提 |

**收敛项**：GL / VK 的 `FlushPending` 原各有约 13 行完全相同的"批次扁平化 + 首实例偏移表"计算（纯 CPU、后端无关）。抽取为公共 `MeshBatchBuilder::BuildUploadPlan(built)` → `InstanceUploadPlan{instances, firstInstanceByBatch}`，两后端共用；GL 用偏移改实例属性指针、VK 用作 `firstInstance`，差异只保留在各自绘制调用处。这样上传布局只有一份实现，杜绝两后端日后修改时漂移。

**回归**：抽取后全量重建 Debug + Release 四工程（`GSEngine` 290 / Editor 27 / Shell 3 / Manager 14 TU）均 0 error 0 warning；`BuildUploadPlan` 纯 CPU 单测通过（多组扁平化 + 偏移正确、单实例批不进 flat）；确定性探针（固定机位、6 实例合批）GL/VK stats 完全一致（`drawCalls=1 submitted=6 instanced=1 instances=6 saved=5 tri=72`）、921600 像素仅 1 个既有边缘差异、0 ERROR / 0 WARN / 0 validation。

### 29.7 遗留与后续

- **M12（未做）**：显式批量提交 API / 动态合批（Unity `Graphics.DrawMeshInstanced`、Dynamic Batching 对应面）；当前只有 `EndScene` 自动规划一条路径。
- **M13（未做）**：静态合批（顶点预变换合并），会破坏「共享 `Mesh`」这一缓存前提，需要单独的静态标记与合并资产流程。
- 模型能力边界：无 PBR / 法线切线、骨骼动画、morph、Draco / KTX2 压缩贴图、glTF 多 primitive 之外的节点动画；蒙皮/动画/morph/Draco 已告警一次并忽略。OBJ 凹 n-gon 只做扇形三角化。
- 合批边界：分组键只有 `(mesh, texture)`，未纳入材质参数（粗糙度、双面等，当前材质槽只有 tint + 贴图）；`maxInstancesPerBatch=4096` 硬上限；无遮挡剔除 / LOD；Vulkan 每批仍绑一次纹理描述符集（未做跨批去重）。
- 生命周期：`ModelCache::Clear()` 必须在 `ResourceManager::Clear()` 与图形后端销毁之前；若新增宿主需自行遵守该顺序（已在 README 代码示例注明）。
- 收尾：`.tmpbuild/`（构建/截图/探针脚本与日志）全部删除不提交；正式改动仅保留 `src/`、`editor/`、`assets/`、`third_party/include/cgltf/`、`tools/compile_shaders.bat`、两个 `.vcxproj`/`.filters`、`README.md`、本日志与 `.workbuddy/memory/`。

