#pragma once

#include "core/Time.h"
#include "core/Types.h"   // Extent2D：本头文件直接用到了它，必须自己包含
#include "render/GraphicsApi.h"

namespace gs {

class IWindow;
class IInput;
class IDevice;
class IFramebuffer;
class AudioSystem;
class ResourceManager;
class AssetServices;

// 服务集合：Application 构造它，按引用交给每个 Layer。
//
// 设计原则：只放"当前阶段真实存在"的服务。
// M2 加了 Renderer2D、M3 加了 AudioSystem 之后再扩展字段，
// 不预先塞一堆永远是 nullptr 的指针——那种结构会让人分不清
// "这个服务还没实现"和"这个服务初始化失败了"。
//
// 生命周期：所有引用指向的服务都由 Application 拥有，
// 且保证比 EngineContext 活得久。Layer 只能在 OnAttach ~ OnDetach 之间使用它。
struct EngineContext {
    IWindow& window;
    IInput& input;
    IDevice& device;

    // 音频门面。**总是存在**，但没有声卡时 IsValid() 为 false，
    // 此时所有播放调用都是空操作——所以调用方不需要判空，
    // 只要不假设"调了 Play 就一定有声音"。
    AudioSystem& audio;

    // 资源缓存（纹理 / 着色器）。**全引擎唯一一份**，由 Application 拥有。
    //
    // 为什么它是全局的而不是每层一个：
    //   同一张图被两个层用是常态（控制台与游戏都用 fonts/gui/noto16.png）。
    //   每层一个缓存的结果是同一张 2048×1024 的图集被解码两次、上传两次，
    //   多占 8MB 显存，而且热重载只刷新其中一份——两个层对"同一资源"的看法会分叉。
    //
    // 使用的两条规矩（违反第一条会得到悬空指针，且往往隔很久才崩）：
    //   1. **层不许调 Clear()**。清空是 Application 关机时的职责，且必须在
    //      所有 Layer 都 Detach 之后——层里的 `const ITexture*` 全是借来的裸指针。
    //   2. 层不许缓存 `ITexture*` 到本层生命周期之外。热重载是**原地更新**，
    //      指针不变；但 Clear 之后全部失效。
    ResourceManager& resources;

    // 资产服务实例入口（模型/图元缓存 + 资产账本）。由 Application 持有。
    // 新代码优先经此使用；ModelCache/PrimitiveMeshCache 的静态 API 仍保持兼容。
    AssetServices& assets;

    // 当前激活的图形后端（OpenGL / Vulkan）。只读信息，供 HUD / 调试 / 日志展示；
    // Layer 不需要根据它分支——所有绘制仍然只走 IRenderer2D 等公共接口。
    GraphicsApi api;

    // 当前帧的时间间隔。Application 每帧更新一次，Layer 只读。
    TimeStep frameTime;

    // 当前渲染目标的尺寸（**不是**窗口尺寸）。
    // 开启虚拟分辨率时它是 320×240，否则等于窗口尺寸。
    //
    // 为什么单独给一个字段：Layer 需要用它设置 Camera2D 的视口，
    // 而 Layer 不该知道"虚拟分辨率开没开"——那是 Application 的编排细节。
    // 用 renderSize 的代码在两种模式下都正确。
    Extent2D renderSize;

    // 窗口尺寸（物理像素）。只有 UI / 调试层需要按屏幕像素绘制时才用得到。
    Extent2D windowSize;

    // 当前离屏渲染目标（开启虚拟分辨率时非空；直接渲染到窗口时为 nullptr）。
    // 只读借用，由 Application 拥有，生命周期与 renderSize 一致。
    // 3D 层用它判断是否有带深度的目标（HasDepth()）并在 Bind 之后 ClearDepth()；
    // 2D 层不需要碰它（Application 已经在每帧开头 Bind 好）。
    IFramebuffer* framebuffer = nullptr;

    // 固定步长参数（M9.7）：来自 AppConfig（宿主可覆盖），Application 固定步循环与
    // 编辑器播放期物理/单步共用同一份，避免两套时间线各写各的。
    float fixedDt = 1.0f / 60.0f;
    int maxFixedSteps = 5;

    // 时间配置（权威源）。Application 从 AppConfig 构造并写入；Layer 只读。
    // fixedDt / maxFixedSteps 是它的便捷镜像，保持既有调用点不变。
    TimeSettings time;

    // 物理子步实际值（派生自 time.PhysicsSubStep()），供 HUD / 调试展示。
    double physicsSubStepDt = 1.0 / 60.0;
    int maxPhysicsSubSteps = 5;
};

} // namespace gs
