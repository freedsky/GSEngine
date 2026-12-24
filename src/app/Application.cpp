#include "app/Application.h"

#include "app/EngineContext.h"
#include "core/Event.h"
#include "core/Log.h"
#include "core/Profiler.h"
#include "foundation/AssetServices.h"
#include "foundation/ModelCache.h"
#include "foundation/AudioSystem.h"
#include "foundation/ResourceManager.h"
#include "platform/Input.h"
#include "platform/Window.h"
#include "render/Device.h"
#include "render/Framebuffer.h"
#include "render/GraphicsBackend.h"
#include "render/Presenter.h"
#include "render/Texture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <thread>
#include <utility>

namespace gs {
namespace {

// 默认值与 docs/CONVENTIONS.md 第 6 节保持一致（AppConfig 可覆盖，见 FixedDt/MaxFixedSteps）。
constexpr double kDefaultFixedDt = 1.0 / 60.0;
constexpr int kDefaultMaxFixedSteps = 5;
constexpr int kMaxAllowedFixedSteps = 1000;
constexpr double kMaxFrameSeconds = 0.25;   // 单帧上限，防死亡螺旋
constexpr double kStatsInterval = 2.0;

// 限速时留给"精调"的余量。
//
// 分两段睡的原因：任何 sleep 都有系统性偏差，方向永远是"晚"。
// 本机实测高精度定时器睡 15.17ms 实际 15.22~16.03ms（最大超额 0.86ms），
// 所以先在"还差 kSpinMargin"处醒来——把睡眠误差关进这个余量里——
// 剩下这点用 yield 自旋对齐。yield 让出时间片、不占满一个核：
// 比 Sleep(0) 空转省电，比 busy-loop 温和。
//
// 余量不能太小（吃掉睡眠误差就晚了），也不能太大（自旋烧 CPU）：
// 取 1.0ms 覆盖实测最大超额 0.86ms，60fps 下自旋约占 6% 的一个核。
// 目标帧率默认取显示器刷新率（见 AppConfig::targetFps）：这不是"跟 vsync 抢活"，
// 而是因为 vsync 本身钉不住帧率——它只阻塞到下一个 vblank，见 IWindow::DisplayRefreshRate。
constexpr double kSpinMargin = 0.0010;

// 提交提前量：节拍结束得比 deadline 早这么多，让"提交"落在 vblank **之前**。
//
// 为什么需要它：vsync 的交换**不保证阻塞**。DWM 下 swap chain 深度是 2，队列没满时
// SwapWindow 立即返回（M5 的插桩数据：240 帧严格奇偶交替，一对合计 6.06ms）。
// 所以"这一帧到底上不上屏"取决于提交时刻落在 vblank 的哪一侧：
//   早于 vblank → 本周期上屏，交换顺手把剩余时间吃掉，不多也不少；
//   晚于 vblank → 要等**下一个**周期，这一帧的帧时间凭空多出 6.06ms。
// 实测代价：提交点越靠近边界，掉帧越频繁——控制台打开（每帧多画十几行文字）时
// 165Hz 掉到 144fps，就是这个原因。
// 所以节拍不等满整个预算，留 2ms 收工；剩下的时间由交换去消化。
// 注意这不是"缩短帧时间"：deadline 网格仍按固定步长推进，帧率不变，只是提交更早。
constexpr double kSubmitSlack = 0.0020;

// 上限的硬边界。1fps 会让主循环慢到像卡死，1000 以上则毫无意义（本机是 165Hz）；
// 夹在这里主要是防"命令里手滑多打一个零"变成客户端假死。
constexpr int kMaxTargetFps = 1000;

} // namespace

Application::Application(const AppConfig& config) : m_Config(config) {
    // -1 表示"待定"：刷新率要等窗口建好才知道，解析在 Initialize() 里做完。
    m_TargetFps = m_Config.targetFps;

    m_FixedDt = m_Config.fixedDt;
    if (!std::isfinite(m_FixedDt) || !(m_FixedDt > 0.0) || m_FixedDt > 1.0) {
        GS_LOG_WARN("固定步长配置非法（fixedDt={}），回退默认 {:.5f}s", m_Config.fixedDt,
                    kDefaultFixedDt);
        m_FixedDt = kDefaultFixedDt;
    }
    m_MaxFixedSteps = m_Config.maxFixedSteps;
    if (m_MaxFixedSteps < 1 || m_MaxFixedSteps > kMaxAllowedFixedSteps) {
        GS_LOG_WARN("固定步长配置非法（maxFixedSteps={}，合法范围 1..{}），回退默认 {}",
                    m_Config.maxFixedSteps, kMaxAllowedFixedSteps, kDefaultMaxFixedSteps);
        m_MaxFixedSteps = kDefaultMaxFixedSteps;
    }
    GS_LOG_INFO("固定步长配置: fixedDt={:.5f}s maxFixedSteps={}", m_FixedDt, m_MaxFixedSteps);

    // 组装唯一权威时间配置（T1-A）：逻辑固定步为权威，物理子步从它派生或显式指定。
    m_Time.fixedDeltaSeconds = m_FixedDt;
    m_Time.maxFixedStepsPerFrame = m_MaxFixedSteps;
    m_Time.physicsSubStepSeconds =
        (std::isfinite(m_Config.physicsSubStepDt) && m_Config.physicsSubStepDt > 0.0)
            ? m_Config.physicsSubStepDt
            : 0.0;
    m_Time.maxPhysicsSubSteps =
        (m_Config.maxPhysicsSubSteps >= 1) ? m_Config.maxPhysicsSubSteps : kDefaultMaxFixedSteps;
    // 一致性校验：物理子步与逻辑固定步应成整数比（否则子步累加会缓慢漂移）。
    {
        const double sub = m_Time.PhysicsSubStep();
        const double ratio = (sub > 0.0) ? (m_Time.fixedDeltaSeconds / sub) : 0.0;
        if (sub > 0.0 && std::fabs(ratio - std::round(ratio)) > 1e-6) {
            GS_LOG_WARN("物理子步与逻辑固定步不成整数比（fixedDt={:.5f}s, physicsSubStep={:.5f}s），"
                        "长期可能出现子步漂移",
                        m_Time.fixedDeltaSeconds, sub);
        }
    }
    GS_LOG_INFO("时间配置: logicFixedDt={:.5f}s maxFixedSteps={}, physicsSubStep={:.5f}s "
                "maxSubSteps={}",
                m_Time.fixedDeltaSeconds, m_Time.maxFixedStepsPerFrame, m_Time.PhysicsSubStep(),
                m_Time.maxPhysicsSubSteps);

    if (!Initialize()) {
        GS_LOG_ERROR("Application 初始化失败");
    }
}

Application::~Application() {
    Shutdown();
}

bool Application::IsValid() const noexcept {
    return m_Initialized && m_Window && m_Input && m_Device && m_Context;
}

bool Application::InitGraphics() {
    // 注册内置后端（GL 后端始终在；Vulkan 在 M3 接入后在这里一并注册）。
    // 显式注册而不是静态自注册：GSEngine 是静态库，未被引用的全局对象会被链接器裁掉。
    RegisterAllBuiltinBackends();

    // 候选序列：Auto = Vulkan → OpenGL；显式值 = 只用那一个（失败不静默回退）。
    std::array<GraphicsApi, 2> candidates{};
    int candidateCount = 0;
    if (m_Config.api == GraphicsApi::Auto) {
        candidates[candidateCount++] = GraphicsApi::Vulkan;
        candidates[candidateCount++] = GraphicsApi::OpenGL;
    } else {
        candidates[candidateCount++] = m_Config.api;
    }

    for (int i = 0; i < candidateCount; ++i) {
        const GraphicsApi api = candidates[i];
        const bool hasNext = candidateCount > 1 && i + 1 < candidateCount;

        // 先查后端是否已注册：未注册时不必浪费一次建窗/销毁窗口。
        IGraphicsBackend* backend = FindBackend(api);
        if (backend == nullptr) {
            // 尚未注册（例如 Vulkan 后端还没接入）：与初始化失败同等对待，允许回退。
            GS_LOG_WARN("图形后端 {} 未注册/不可用{}", ToString(api),
                        hasNext ? "，尝试下一个候选" : "");
            continue;
        }

        // 窗口类型必须在 SDL 建窗前确定：OpenGL 要 GL 上下文，Vulkan 只要 SDL_WINDOW_VULKAN。
        auto window = CreateWindow(WindowDesc{
            .width = m_Config.width,
            .height = m_Config.height,
            .title = m_Config.title,
            .vsync = m_Config.vsync,
            .api = api,
        });
        if (!window) {
            GS_LOG_WARN("图形后端 {}: 窗口创建失败{}", ToString(api),
                        hasNext ? "，尝试下一个候选" : "");
            continue;
        }

        if (!backend->Init(*window)) {
            GS_LOG_WARN("图形后端 {} 初始化失败{}", ToString(api),
                        hasNext ? "，尝试下一个候选" : "");
            continue;
        }

        // 激活后端：之后所有公共 CreateXxx 工厂都会转发到它。
        SetActiveBackend(backend);
        m_Backend = backend;
        m_Device = backend->Device();
        m_Window = std::move(window);
        GS_LOG_INFO("图形后端: {} ({})", m_Backend->Name(), ToString(m_Backend->Api()));
        return true;
    }

    GS_LOG_ERROR("没有可用的图形后端（请求: {}）", ToString(m_Config.api));
    return false;
}

bool Application::Initialize() {
    if (!InitGraphics()) {
        return false;
    }

    // ---- 目标帧率：-1 表示"按显示器刷新率自动" ----
    // 必须在窗口建好之后才能问刷新率。
    if (m_TargetFps < 0) {
        const float hz = m_Window->DisplayRefreshRate();
        m_TargetFps = (hz > 1.0f) ? static_cast<int>(std::lround(hz)) : 0;
        if (m_TargetFps > 0) {
            GS_LOG_INFO("目标帧率: {} fps（自动取显示器刷新率；targetfps 0 关闭限速）",
                         m_TargetFps);
        } else {
            GS_LOG_WARN(
                "目标帧率: 读不到显示器刷新率，不限制——帧率可能超过刷新率，"
                "多渲染的那一遍会被覆盖丢弃（见 IWindow::DisplayRefreshRate 的注释）");
        }
    }

    m_Input = CreateInput();
    if (!m_Input) {
        GS_LOG_ERROR("输入系统创建失败");
        return false;
    }

    // 音频是可选服务：没声卡、被独占、CI 机器上都不该让游戏起不来。
    // 对象一定要创建——EngineContext 里存的是它的引用，Layer 据此可以无脑调用。
    m_Audio = std::make_unique<AudioSystem>();
    if (!m_Audio->Init()) {
        GS_LOG_WARN("音频初始化失败，将以无声模式运行");
    }

    // 资源缓存：全引擎唯一一份，所有层共用同一张纹理。
    // 位置有讲究——必须在 Device 之后（纹理上传要活着的 GL 上下文），
    // 且在 EngineContext 之前（上下文里存的是它的引用）。
    // 构造本身不碰 GL，真正加载发生在各层 OnAttach 里。
    m_Resources = std::make_unique<ResourceManager>();

    // 资产服务实例（模型/图元缓存 + 资产账本）。必须在 ResourceManager 之后创建。
    m_Assets = std::make_unique<AssetServices>(*m_Resources);

    // 构造服务集合。引用绑定到这里创建的服务，生命周期由成员声明顺序保证。
    m_Context = std::make_unique<EngineContext>(EngineContext{
        *m_Window, *m_Input, *m_Device, *m_Audio, *m_Resources, *m_Assets, m_Backend->Api()});
    m_Context->fixedDt = static_cast<float>(m_Time.fixedDeltaSeconds);
    m_Context->maxFixedSteps = m_Time.maxFixedStepsPerFrame;
    m_Context->time = m_Time;
    m_Context->physicsSubStepDt = m_Time.PhysicsSubStep();
    m_Context->maxPhysicsSubSteps = m_Time.maxPhysicsSubSteps;

    // 默认"渲染目标 = 窗口"；开启虚拟分辨率后再覆盖 renderSize。
    m_Context->renderSize = m_Window->Size();
    m_Context->windowSize = m_Window->Size();

    // 虚拟分辨率：两个尺寸都 > 0 才启用。
    if (m_Config.virtualWidth > 0 && m_Config.virtualHeight > 0) {
        FramebufferDesc desc;
        desc.width = m_Config.virtualWidth;
        desc.height = m_Config.virtualHeight;
        desc.filter = TextureFilter::Nearest;   // 像素图放大必须最近邻
        desc.depth = m_Config.depthBuffer;      // 3D 需要深度附件；2D 默认 false

        m_Framebuffer = CreateFramebuffer(desc);
        m_Presenter = CreatePresenter();

        if (!m_Framebuffer || !m_Presenter) {
            // 降级而不是失败：游戏逻辑本身不依赖虚拟分辨率，
            // 因为呈现层坏掉就整个游戏起不来，代价太大。但日志必须是 ERROR 级别。
            GS_LOG_ERROR("虚拟分辨率初始化失败，退回直接渲染到窗口");
            m_Framebuffer.reset();
            m_Presenter.reset();
        } else {
            m_Context->renderSize = Extent2D{desc.width, desc.height};
            // Layer 通过 EngineContext 只读拿到离屏目标（3D 层据此 ClearDepth / 判断 HasDepth）。
            m_Context->framebuffer = m_Framebuffer.get();
            const PresentRect rect =
                ComputePresentRect(m_Context->renderSize, m_Context->windowSize);
            GS_LOG_INFO("虚拟分辨率 {}x{} → 窗口 {}x{}（{:g} 倍，偏移 {},{})",
                         desc.width, desc.height, m_Context->windowSize.width,
                         m_Context->windowSize.height,
                         static_cast<double>(rect.width) / desc.width, rect.x,
                         rect.y);
        }
    }

    m_Initialized = true;
    GS_LOG_INFO("Application 初始化完成 ({}x{})", m_Config.width, m_Config.height);
    return true;
}

void Application::Shutdown() {
    // 顺序：先让 Layer Detach，再销毁它们依赖的服务。
    m_Layers.Clear();
    m_PendingLayers.clear();

    // 资源缓存要在这里清：① 所有层已经 Detach，没人还持有那些裸指针；
    // ② GL 上下文还活着（Device 在下面才关），glDeleteTextures 才有意义。
    // 这条顺序反过来的表现是"退出时崩溃"或"纹理泄漏"，两种都很难联想到是顺序问题。
    // 模型缓存先清：其 Model 持有 GPU Mesh（VAO/VBO/IBO），且材质槽借用 ResourceManager
    // 的 ITexture*——必须在资源缓存清空与图形后端关闭之前销毁。
    if (m_Assets) {
        m_Assets->Clear(); // ModelCache + PrimitiveMeshCache（顺序早于 ResourceManager::Clear）
    }
    if (m_Resources) {
        m_Resources->Clear();
    }

    m_Context.reset();
    m_Assets.reset();
    m_Resources.reset();

    // 音频先关：它要在 SDL_Quit 之前停掉设备（SDL_Quit 在窗口析构里）。
    // 也不依赖 GL 上下文，所以放在 FBO/Presenter 之前或之后都行，这里放在前面。
    if (m_Audio) {
        m_Audio->Shutdown();
        m_Audio.reset();
    }

    // 先释放与图形上下文绑定的对象（FBO、呈现器），再关后端（Vulkan 需要先销毁
    // surface 再销毁窗口，所以后端 Shutdown 必须早于 m_Window.reset）。
    m_Presenter.reset();
    m_Framebuffer.reset();

    if (m_Backend != nullptr) {
        m_Backend->Shutdown();
        m_Backend = nullptr;
    }
    m_Device = nullptr;
    m_Input.reset();
    m_Window.reset();

    m_Initialized = false;
}

void Application::PushLayer(std::unique_ptr<Layer> layer) {
    if (!layer) {
        GS_LOG_WARN("Application::PushLayer 收到空指针，已忽略");
        return;
    }
    m_PendingLayers.push_back(PendingLayer{std::move(layer), false});
}

void Application::PushOverlay(std::unique_ptr<Layer> overlay) {
    if (!overlay) {
        GS_LOG_WARN("Application::PushOverlay 收到空指针，已忽略");
        return;
    }
    m_PendingLayers.push_back(PendingLayer{std::move(overlay), true});
}

void Application::ApplyPendingLayers() {
    if (m_PendingLayers.empty()) {
        return;
    }

    // 先整体搬走，再遍历。这样 OnAttach 里再次 PushLayer 也不会
    // 让正在遍历的容器失效；新请求会留到下一帧处理。
    std::vector<PendingLayer> pending = std::move(m_PendingLayers);
    m_PendingLayers.clear();

    for (auto& item : pending) {
        if (!item.layer) {
            continue;
        }

        item.layer->OnAttach(*m_Context);

        Layer* raw = item.layer.get();
        if (item.overlay) {
            m_Layers.PushOverlay(std::move(item.layer));
        } else {
            m_Layers.PushLayer(std::move(item.layer));
        }

        GS_LOG_INFO("Layer attached: {}", raw->GetName());
    }
}

void Application::ProcessEvents() {
    m_Window->PollEvents();

    while (auto event = m_Window->PollEvent()) {
        // 设备先更新视口，再让 Layer 处理事件——即使某层把 resize 拦下，
        // 渲染尺寸也必须已经正确。
        if (event->GetType() == EventType::WindowResize) {
            auto& resize = static_cast<WindowResizeEvent&>(*event);
            const Extent2D size{resize.Width(), resize.Height()};
            m_Device->OnResize(size);

            // 窗口尺寸总是记录；渲染目标尺寸只在"没开虚拟分辨率"时跟随窗口。
            m_Context->windowSize = size;
            if (!m_Framebuffer) {
                m_Context->renderSize = size;
            }
        }

        // 输入层是观察者：先更新按键状态，再让 Layer 消费事件。
        m_Input->OnEvent(*event);

        // 逆序分发：overlay 最后入栈，最先拿到事件，可以拦截。
        for (auto it = m_Layers.rbegin(); it != m_Layers.rend(); ++it) {
            if ((*it)->OnEvent(*event)) {
                break;
            }
        }
    }
}

void Application::Update(float frameSeconds) {
    m_Accumulator += frameSeconds;

    // 固定步长：逻辑与物理必须可复现，不吃真实帧率。
    int steps = 0;
    {
        // 子区段：固定步长循环跑了几轮是帧时间抖动的常见来源
        // （上一帧欠了两步，这一帧就要补），单独计时才看得出来。
        GS_PROFILE_SCOPE("Update/Fixed");
        while (m_Accumulator >= m_FixedDt && steps < m_MaxFixedSteps) {
            for (auto& layer : m_Layers) {
                layer->OnFixedUpdate(static_cast<float>(m_FixedDt));
            }
            m_Accumulator -= m_FixedDt;
            ++steps;
        }
    }

    // 追不上就丢弃剩余时间，宁可变慢也不卡死。
    if (steps == m_MaxFixedSteps) {
        m_Accumulator = 0.0;
    }
    m_FixedStepsLastFrame = steps;

    // 可变步长：动画、UI、相机平滑。
    {
        GS_PROFILE_SCOPE("Update/Layers");
        for (auto& layer : m_Layers) {
            layer->OnUpdate(frameSeconds);
        }
    }

    // 音频放最后：本帧 Layer 里新起的音效这一帧就能开始推进淡化，
    // 而回收播完的实例也不占着这一帧的音效池名额。
    if (m_Audio) {
        m_Audio->Update(frameSeconds);
    }
}

void Application::Render() {
    // 顺序说明：
    //   ① BeginFrame 最先 —— GL 为空操作；Vulkan 要在这里等 fence、获取交换链图像、
    //      开始录制命令缓冲，之后才能开渲染通道（Framebuffer::Bind 在 VK 下 = BeginRenderPass）。
    //   ② Bind 离屏目标（开启虚拟分辨率时）—— Bind 同时把视口设成虚拟尺寸，
    //      所以 Layer 里的 Clear / 绘制都只作用于 320×240 那块纹理。
    m_Device->BeginFrame();

    if (m_Framebuffer) {
        m_Framebuffer->Bind();
    }

    {
        GS_PROFILE_SCOPE("Render/Layers");
        for (auto& layer : m_Layers) {
            layer->OnRender();
        }
    }

    if (m_Framebuffer && m_Presenter) {
        // 名字叫 Blit 而不是 Present：这一段只量"把 320×240 放大画到窗口"这一步（通常几十微秒），
        // 真正的呈现/等垂直同步发生在下面的 EndFrame 里，那是另一段。
        // 早先把这段叫 Present、又没给 Swap 插桩，结果 Render 有 2.1ms 找不到归属。
        GS_PROFILE_SCOPE("Render/Blit");
        m_Framebuffer->Unbind();   // GL：切回默认帧缓冲，否则会画到纹理里；VK：结束离屏渲染通道
        // Presenter 自己会重设视口（先整窗清黑，再设整数倍矩形），
        // 所以这里不需要额外恢复 Device 的视口。
        m_Presenter->Present(*m_Framebuffer->ColorAttachment(),
                             m_Window->Size());
    }

    {
        // GL：SwapBuffers 是**真正会阻塞**的一步（vsync / 队列满），也是帧时间的主要去向。
        // VK：这里结束命令缓冲、提交、呈现；FIFO 模式下同样会在 present 上等待。
        // 它单独成段才看得出"vsync 到底有没有生效"：165Hz 下正常应≈6.06ms。
        GS_PROFILE_SCOPE("Render/Swap");
        m_Device->EndFrame();
    }
}

void Application::SetTargetFps(int fps) noexcept {
    // 夹一层：调用方（命令）已经校验过，这里再兜一次——
    // 限速是"少算几遍"的开关，不该有能力把主循环锁死。
    const int next = std::clamp(fps, 0, kMaxTargetFps);
    if (next != m_TargetFps) {
        // 换了拍子就作废旧网格：否则下一帧会拿旧 deadline 比对新预算，
        // 表现是改完命令的头一两帧莫名其妙地"迟到"或"等太久"。
        m_PaceDeadline = 0.0;
        m_TargetFps = next;
    }
}

int Application::TargetFps() const noexcept {
    return m_TargetFps;
}

void Application::LimitFrameRate() {
    if (m_TargetFps <= 0) {
        // 不限：拍子交给 vsync。顺手把网格清掉——将来 `targetfps N` 再打开限速时
        // 应该从那一刻重新起拍，而不是接着用停用前的旧网格（那会立刻判成"迟到"）。
        m_PaceDeadline = 0.0;
        return;
    }

    const double budget = 1.0 / static_cast<double>(m_TargetFps);
    const double now = m_Clock.Now();

    // 首帧、或目标帧率刚被改过：从当前时刻起一拍。
    if (m_PaceDeadline <= 0.0) {
        m_PaceDeadline = now + budget;
    }

    // 已经超预算：**不补睡**。补睡等于"把这一帧欠的时间摊给后续几帧"，
    // 一次卡顿会连累一串；这里改成重新起拍，只承认这一帧慢了。
    if (now > m_PaceDeadline) {
        m_PaceDeadline = now + budget;
        return;
    }

    // 单独成段：CSV 里 Idle 的占比就是"限速到底省下了多少"。
    GS_PROFILE_SCOPE("Idle");

    // 目标帧率很高时（预算不到 3 倍的提交提前量）按比例缩，
    // 否则 2ms 的提前量会把 1ms 的预算整个吃光，等于悄悄关掉限速。
    const double slack = std::min(kSubmitSlack, budget * 0.35);
    double remaining = m_PaceDeadline - now - slack;

    if (remaining > kSpinMargin) {
        // 用平台高精度睡眠：sleep_for 在这里会睡成 2 个系统 tick（31ms），
        // 60fps 直接掉到 34fps——这是实测出来的，不是推测。
        m_Sleeper.Sleep(remaining - kSpinMargin);
    }

    // 精调阶段：剩下的最后一点用 yield 对齐（让出时间片、不占满一个核）。
    while (true) {
        remaining = m_PaceDeadline - m_Clock.Now() - slack;
        if (remaining <= 0.0) {
            break;
        }
        std::this_thread::yield();
    }

    // 这一句是"节拍不漂移"的关键：网格按**固定步长**推进，与这一帧实际花多久无关。
    // 如果改成"以本帧结束时刻为基准算下一拍"，那么事件 + 更新 + 提交的耗时会被
    // 一帧一帧地叠加上去，几十帧后必然跨过一个 vblank —— 就是日志里 165 掉到 144 的成因。
    m_PaceDeadline += budget;
}

void Application::LogStats(float frameSeconds) {
    m_StatsTimer += frameSeconds;
    ++m_FrameCount;

    if (m_StatsTimer < kStatsInterval) {
        return;
    }

    GS_LOG_INFO("fps≈{:.1f} frames={} fixedSteps={}",
                 m_FrameCount / m_StatsTimer, m_FrameCount, m_FixedStepsLastFrame);

    m_StatsTimer = 0.0;
    m_FrameCount = 0;
}

void Application::Run() {
    if (!IsValid()) {
        GS_LOG_ERROR("Application 未初始化，Run() 直接返回");
        return;
    }

    m_Running = true;
    m_Clock.Reset();
    m_LastTime = 0.0;
    m_PaceDeadline = 0.0; // 节拍网格跟着 Clock 一起归零，首帧重新起拍
    m_Accumulator = 0.0;
    m_StatsTimer = 0.0;
    m_FrameCount = 0;

    while (m_Running && !m_Window->ShouldClose()) {
        // 帧标记必须是最先做的：它把**上一帧**结算进环形缓冲、再开始本帧计时。
        // 少了这一句，所有 GS_PROFILE_SCOPE 都会静默跳过（BeginScope 只会告警一次），
        // 表现是"prof save 说没有可导出的帧"——排查时先看这行在不在。
        Profiler::Get().FrameMark();

        ApplyPendingLayers();

        {
            // 事件阶段单独计时：输入风暴（拖窗口、连按）会把这一段的耗时顶起来，
            // 和 Update/Render 的曲线对不上时，一眼能看出是不是事件在处理上卡了。
            GS_PROFILE_SCOPE("Events");
            m_Input->NewFrame();
            ProcessEvents();
        }

        // 真实帧间隔，钳制到 0.25s。
        const double now = m_Clock.Now();
        const double frame = std::min(now - m_LastTime, kMaxFrameSeconds);
        m_LastTime = now;

        // 让本帧的 Layer 看到统一的时间。
        m_Context->frameTime = TimeStep(static_cast<float>(frame));

        {
            GS_PROFILE_SCOPE("Update");
            Update(static_cast<float>(frame));
        }
        {
            GS_PROFILE_SCOPE("Render");
            Render();
        }
        LogStats(static_cast<float>(frame));

        // 帧尾等待。放在最后一步：本帧的活都干完了，多出来的预算才该拿去做别的事
        // （限速、省电），而不是"先睡再干活"——那会把输入延迟拉长一整帧。
        LimitFrameRate();
    }

    m_Running = false;
    GS_LOG_INFO("主循环结束");
}

void Application::Close() {
    m_Running = false;
    if (m_Window) {
        m_Window->RequestClose();
    }
}

} // namespace gs
