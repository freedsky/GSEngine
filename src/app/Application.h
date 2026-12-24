#pragma once

#include <memory>
#include <vector>

#include "app/Layer.h"
#include "core/Time.h"
#include "platform/Timing.h"
#include "render/GraphicsApi.h"

namespace gs {

class IWindow;
class IInput;
class IDevice;
class IGraphicsBackend;
class IFramebuffer;
class IPresenter;
class AudioSystem;
class ResourceManager;
class AssetServices;
struct EngineContext;

// 启动配置。和 WindowDesc 分开：以后会有和窗口无关的应用级配置
// （固定步长、日志级别、资源根目录等）。
struct AppConfig {
    int width = 1280;
    int height = 720;
    const char* title = "GSEngine";
    bool vsync = true;

    // 虚拟分辨率：两者都 > 0 时启用。
    // 开启后所有 Layer 都渲染到 virtualWidth×virtualHeight 的离屏纹理，
    // 再按整数倍放大到窗口（四周补黑边）。0 = 关闭，直接渲染到窗口。
    //
    // 默认关闭：不是每个游戏都需要像素级对齐，而开启后会多一次全屏绘制。
    int virtualWidth = 0;
    int virtualHeight = 0;

    // 离屏目标是否附带深度附件（FramebufferDesc::depth）。默认 false：2D 不需要深度，
    // 保持 M1–M6 的单颜色附件布局。3D 渲染需要设为 true 并开启虚拟分辨率。
    bool depthBuffer = false;

    // 帧率上限。
    //   -1（默认）= 自动：有 vsync 时取显示器刷新率，取不到则不限制；
    //    0        = 不限制（完全交给 vsync）；
    //   >0        = 指定值。
    //
    // 为什么默认不再是 0（"交给 vsync"）：实测证明 vsync **钉不住帧率**。
    // swap 只阻塞到下一个 vblank，帧内工作在半个周期左右时，一个刷新周期能挤进
    // 两次提交——165Hz 跑出 330fps，多画的那遍直接被覆盖丢弃。
    // 见 build_check/swap_probe 的实测：CPU 工作 3ms 时有效帧率 268，
    // 几乎不工作时 150（同一台 165Hz 机器）。
    int targetFps = -1;

    // 图形后端选择（仅启动期生效，运行中不热切）：
    //   Auto（默认） = 优先 Vulkan，初始化失败自动回退 OpenGL；
    //   Vulkan       = 只用 Vulkan，失败则启动失败（不静默回退）；
    //   OpenGL       = 只用 OpenGL。
    // 宿主可用命令行 --api=auto|vulkan|opengl 覆盖。
    GraphicsApi api = GraphicsApi::Auto;

    // 固定步长（M9.7）：Application 的 OnFixedUpdate 与编辑器播放期物理共用同一组参数，
    // 宿主可用命令行 --fixeddt=<秒> / --maxfixedsteps=<整数> 覆盖。
    // 非法值（非有限/<=0、maxFixedSteps<1）启动时 WARN 并回退默认值。
    double fixedDt = 1.0 / 60.0;
    int maxFixedSteps = 5;

    // 物理子步：0 = 跟随 fixedDt（推荐）；>0 则单独指定（与 fixedDt 应成整数比，
    // 否则启动 WARN）。用于"逻辑 60Hz、物理 120Hz 子步"等场景。
    double physicsSubStepDt = 0.0;
    int maxPhysicsSubSteps = 5;
};

// 组合根：创建并持有平台/渲染服务，驱动 LayerStack。
// 它不认识任何具体游戏内容；main.cpp 决定 push 哪个 Layer。
class Application {
public:
    explicit Application(const AppConfig& config = {});
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    // 窗口、输入、设备、上下文任一创建失败时为 false。
    // 构造函数不抛异常，失败信息在日志里。
    [[nodiscard]] bool IsValid() const noexcept;

    // 入栈请求会先进入待处理队列，在下一帧开头统一 Apply。
    // 这样可以在 Layer 的回调里安全调用，不会让遍历中的 vector 失效。
    void PushLayer(std::unique_ptr<Layer> layer);
    void PushOverlay(std::unique_ptr<Layer> overlay);

    // 阻塞运行，直到窗口关闭或 Close() 被调用。
    void Run();
    void Close();

    // 帧率上限，0 = 不限。运行期可改（控制台 `targetfps` 命令用它）。
    //
    // 它限制的是**主循环的迭代频率**，不是"上屏频率"——vsync 管后者。
    // 两者同时开着时，实际帧率取较慢的那个。
    void SetTargetFps(int fps) noexcept;
    [[nodiscard]] int TargetFps() const noexcept;

    // 校验后的固定步参数（写入 EngineContext.fixedDt / maxFixedSteps）。
    [[nodiscard]] double FixedDt() const noexcept { return m_FixedDt; }
    [[nodiscard]] int MaxFixedSteps() const noexcept { return m_MaxFixedSteps; }
    // 唯一权威时间配置（供组合根下发给 framework 侧，如 SceneManager::ConfigureTime）。
    [[nodiscard]] const TimeSettings& Time() const noexcept { return m_Time; }

private:
    struct PendingLayer {
        std::unique_ptr<Layer> layer;
        bool overlay = false;
    };

    bool Initialize();
    void Shutdown();
    void ApplyPendingLayers();
    void ProcessEvents();
    void Update(float frameSeconds);
    void Render();
    void LimitFrameRate();
    void LogStats(float frameSeconds);

    // 按 AppConfig.api 选择并初始化窗口 + 图形后端（Auto 时 Vulkan 失败回退 OpenGL）。
    // 成功时填好 m_Window / m_Backend / m_Device；失败写日志并返回 false。
    bool InitGraphics();

    AppConfig m_Config;

    // 声明顺序决定析构顺序（逆序）：LayerStack 最先销毁，
    // 保证 OnDetach 执行时 context 与各服务仍然有效。
    std::unique_ptr<IWindow> m_Window;
    std::unique_ptr<IInput> m_Input;

    // 当前图形后端（注册表持有的单例，不归 Application 所有，只借用）。
    // Shutdown 时在销毁窗口之前调用其 Shutdown()（Vulkan 需要先销毁 surface）。
    IGraphicsBackend* m_Backend = nullptr;

    // 设备归后端所有，这里是观察指针，生命周期 m_Backend->Init 成功之后 ~ Shutdown 之前。
    IDevice* m_Device = nullptr;

    // 音频。声明在 m_Context 之前：EngineContext 里存的是它的引用。
    // 初始化失败也保留对象（IsValid() 为 false），这样 Layer 拿到的引用永远有效。
    std::unique_ptr<AudioSystem> m_Audio;

    // 资源缓存。同样是"EngineContext 存引用"的服务，所以必须声明在它之前。
    // 必须在 Device 之后创建（纹理上传要活着的 GL 上下文）、在 Device 销毁之前 Clear。
    std::unique_ptr<ResourceManager> m_Resources;

    // 资产服务实例（模型/图元缓存 + 资产账本）。声明在 m_Resources 之后：
    // 它引用 m_Resources，必须比 m_Resources 先析构；且其 Clear 早于 ResourceManager::Clear。
    std::unique_ptr<AssetServices> m_Assets;

    // 虚拟分辨率的目标与呈现器。都为空表示直接渲染到窗口。
    // 声明在 m_Device 之后、m_Context 之前：Shutdown 里会在销毁设备前显式 reset，
    // 保证 glDeleteFramebuffers / glDeleteVertexArrays 发生时上下文仍然有效。
    std::unique_ptr<IFramebuffer> m_Framebuffer;
    std::unique_ptr<IPresenter> m_Presenter;

    std::unique_ptr<EngineContext> m_Context;
    LayerStack m_Layers;

    std::vector<PendingLayer> m_PendingLayers;

    Clock m_Clock;
    bool m_Running = false;
    bool m_Initialized = false;

    double m_LastTime = 0.0;

    // 限速的节拍网格：下一个"该收工"的时刻（秒，Clock 时间轴）。
    //
    // 之所以单独一个成员、而不用 m_LastTime 反推：m_LastTime 是"事件处理完的点"，
    // 每帧都会随事件耗时抖动；拿它当基准，抖动会被一帧一帧地累加到节拍上，
    // 几十帧后必然跨过一个 vblank（实测 165Hz 下掉到 144fps）。0 表示待重新起拍。
    double m_PaceDeadline = 0.0;

    double m_FixedDt = 1.0 / 60.0;
    int m_MaxFixedSteps = 5;
    // 唯一权威时间配置（由 AppConfig 构造，派生写入 EngineContext）。
    TimeSettings m_Time;

    double m_Accumulator = 0.0;
    double m_StatsTimer = 0.0;
    int m_FrameCount = 0;
    int m_FixedStepsLastFrame = 0;

    // 0 = 不限。只在主线程读写（Run 循环与命令回调都在主线程），不加锁。
    int m_TargetFps = 0;

    // 高精度睡眠器。整个进程共用这一个定时器句柄——每帧创建/销毁会贵得多。
    // 声明在最后：它没有任何依赖，放在这里不干扰上面那串"顺序即依赖"的成员。
    PreciseSleeper m_Sleeper;
};

} // namespace gs
