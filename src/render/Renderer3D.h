#pragma once

#include <cstddef>
#include <memory>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/GraphicsApi.h"
#include "render/Material.h"
#include "render/PostProcess.h"
#include "render/RenderDebug.h"

namespace gs {

class Camera3D;
class Mesh;
class ITexture;
struct ShaderSource;
struct LightStack;

// 3D 一帧的渲染统计。BeginScene 时清零，EndScene 后为最终值。
// 与 Renderer2DStats 完全独立：两个渲染器互不清对方的统计。
struct Renderer3DStats {
    std::size_t drawCalls = 0;        // 本帧实际发出的 GPU draw 次数（合批后 = 批次数）
    std::size_t triangleCount = 0;    // 本帧实际提交的三角形数（索引数 / 3 × 实例数）

    // ---- 自动合批（M11）观测字段（追加，不改旧字段语义）----
    std::size_t submittedDraws = 0;   // 合批前成功入队的 DrawMesh 次数（= 实例总数）
    std::size_t instancedDraws = 0;   // 走实例化管线的 draw 次数（每批 ≥ 2 实例）
    std::size_t instancesDrawn = 0;   // 实际提交的实例总数（含单实例）
    std::size_t savedDraws = 0;       // 因合批省下的 draw 次数（submittedDraws - 实际提交次数）

    // ---- 选光观测字段（M15.2）----
    // 同一 (mesh, texture) 的第 2 个及以后选光分组数：仅因 per-object 选光不同而多拆出的批次数
    // （不含 maxInstancesPerBatch 分块；合批关闭时恒为 0）。submittedDraws 口径保持不变：
    // 仍是合批前成功入队的 DrawMesh 次数（= 实例总数）。
    std::size_t lightSplitBatches = 0;

    // ---- 材质 / 管线缓存观测字段（M15.4）----
    // 产出本帧统计的后端（OpenGL / Vulkan；BeginScene 时写入）：
    //   GL 是可变状态机，没有管线对象，pipelineCache* 不适用（恒 0）；
    //   VK 按管线缓存 key 创建 VkPipeline，下方两项才有意义。
    GraphicsApi backend = GraphicsApi::Auto;
    // VK：当前图形管线缓存条目数（GL 恒 0——直接设置状态机，没有管线对象）；
    std::size_t pipelineCacheEntries = 0;
    // VK：本帧因缓存达到上限（256）被 LRU 逐出的条数（GL 恒 0）；
    std::size_t pipelineCacheEvictions = 0;
    // 本帧实际提交的遮罩队列 / 半透明队列 GPU draw 次数（逐物体绘制，不计入实例化）。
    std::size_t alphaTestDraws = 0;
    std::size_t translucentDraws = 0;

    // ---- HDR / 后处理链观测字段（M15.5）----
    // 本帧是否真正走了 HDR 后处理链（PostChainDesc.enabled 且资源就绪）。
    bool postChainActive = false;
    // 本帧 HDR 场景目标实际使用的 MSAA 采样数（1/2/4；不走链时恒为 1）。
    int postMsaaSamples = 1;
    // 本帧执行的后处理全屏 pass 总数（含 bloom 内部降/升采样与最终 present；不含 HDR 场景 pass）。
    std::size_t postPasses = 0;

    // ---- 观测字段（M15.6）----
    // GPU 逐 pass 计时（异步读回：GL 用 GL_TIME_ELAPSED 查询双槽 / VK 用时间戳查询池双槽；
    // 显示的是最近一帧完成测得的数值，有 1–2 帧延迟）。后端不支持或尚未测得时为 0。
    bool gpuTimingActive = false;
    float gpuShadowMs = 0.0f;   // 阴影深度预通道（级联 + 聚光图集全部层）
    float gpuSceneMs = 0.0f;    // 主场景绘制（含 HDR 场景 pass）
    float gpuPostMs = 0.0f;     // 后处理链（resolve + 效果序列 + present）；关链时为 0
    float gpuTotalMs = 0.0f;    // 三段之和
    // 本帧阴影深度预通道的 draw 提交数 / 三角形数（全部层合计）。
    std::size_t shadowDrawCalls = 0;
    std::size_t shadowTriangles = 0;
    // 本帧经 UBO 上传的光照数据字节数（LightingUboData，5120 B；未上传 = 0）。
    std::size_t uboUploadBytes = 0;
    // 本帧生效的调试视图档位（RenderDebugView）。
    RenderDebugView debugView = RenderDebugView::Lit;
};

// 3D 渲染器：透视相机 + 深度测试 + 简单光照/贴图的网格绘制。
//
// 职责边界（与 IRenderer2D 同构）：
//   - **不读文件**：网格着色器源码由调用方传入（上层用 Renderer3DFactory）；
//   - **不持有网格/纹理/相机**：网格由调用方通过 Mesh 创建并持有，纹理由调用方管理；
//   - 只依赖公共接口（Shader / Texture / VertexArray），不感知 OpenGL / Vulkan；
//   - 与 2D 相互独立：有自己的统计、自己的状态开关，BeginScene/EndScene 成对恢复
//     渲染状态——3D 之后画 2D（HUD/文字/控制台）与纯 2D 场景不受影响。
//
// 使用流程（要求当前渲染目标带深度附件，即 FramebufferDesc::depth == true）：
//   target.Bind();
//   device.Clear();           // 颜色
//   target.ClearDepth();      // 深度清到 1.0
//   renderer3d.BeginScene(camera3d);
//   renderer3d.DrawMesh(mesh, model, texture, tint);
//   renderer3d.EndScene();    // 可选地恢复状态，之后可继续用 Renderer2D
//
// 渲染状态约定：
//   - 深度测试开启（GL_LESS / VK_COMPARE_OP_LESS），深度写入开启；
//   - 不透明绘制：混合关闭（颜色 alpha 不参与混合，tint.rgb 乘到材质颜色上）；
//   - 背面剔除关闭（两侧可见，也与投影修正后的绕序无关）；
//   - 模型矩阵约定支持旋转 / 平移 / 等比缩放；法线按 mat3(model) 变换后归一化。
class IRenderer3D {
public:
    virtual ~IRenderer3D() = default;

    IRenderer3D(const IRenderer3D&) = delete;
    IRenderer3D& operator=(const IRenderer3D&) = delete;

    // 开始一帧：记录相机矩阵（GL 约定）并清空统计。
    // 不读取/修改渲染目标，也不清屏——清屏与清深度由调用方在 Bind 后负责。
    virtual void BeginScene(const Camera3D& camera) = 0;

    // 提交一个网格。
    //   mesh    ：由 Mesh::Create 创建（顶点位置/法线/UV 布局）；
    //   model   ：模型矩阵（世界变换）；
    //   texture ：基础颜色贴图；nullptr 表示使用渲染器内置的 1×1 白纹理（纯色 × tint）；
    //   tint    ：乘到贴图颜色上的 RGBA 系数（alpha 目前不参与混合）。
    // 必须在 BeginScene 与 EndScene 之间调用；非法调用只告警一次并忽略，不会崩溃。
    virtual void DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                          const glm::vec4& tint = glm::vec4{1.0f, 1.0f, 1.0f, 1.0f}) = 0;

    // 设置当前材质（M15.4）：之后调用 4 参 DrawMesh 时使用该材质（逐 draw 状态）。
    // 默认实现为空操作，旧渲染器实现兼容；GL / VK 覆盖。UI 3D 渲染器的 alpha 混合/深度写
    // 仍可继续用 SetAlphaBlend / SetDepthWrite（内部即改写该材质状态）。
    virtual void SetMaterial(const MaterialDesc& material) { (void)material; }

    // 带材质的网格绘制（M15.4）：材质含管线状态（blend/depthTest/depthWrite/cull）与 alpha test。
    // 默认实现忽略材质并转发到 4 参版本，保持旧渲染器实现兼容。
    virtual void DrawMesh(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                          const glm::vec4& tint, const MaterialDesc& material) {
        (void)material;
        DrawMesh(mesh, model, texture, tint);
    }

    // 指定 UV 子矩形（归一化）的网格绘制：UI 3D 文本逐字形采样字体图集子区用。
    // 默认实现忽略 uvRect、回退到 DrawMesh（仍画整图）；GL / VK 后端均已覆盖实现。
    virtual void DrawMeshUV(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint, const Rect& uvRect) {
        (void)uvRect;
        DrawMesh(mesh, model, texture, tint);
    }

    // 无光照网格（M15.1.4，MeshRenderer.receiveLight=false）：直接输出贴图 × tint 原色，
    // 跳过光照与雾。默认实现回退 DrawMesh（旧渲染器保持有光行为）。
    virtual void DrawMeshUnlit(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                               const glm::vec4& tint = glm::vec4{1.0f, 1.0f, 1.0f, 1.0f}) {
        DrawMesh(mesh, model, texture, tint);
    }

    // 无光照 + 材质的网格绘制（M15.4）：无光照且带 alpha test / 半透明的材质（如自发光叶片）。
    // 默认实现忽略材质并转发到无光照 4 参版本。
    virtual void DrawMeshUnlit(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                               const glm::vec4& tint, const MaterialDesc& material) {
        (void)material;
        DrawMeshUnlit(mesh, model, texture, tint);
    }

    // 结束一帧：把本帧收集的 DrawMesh 提交（自动合批在此时发生），并恢复 2D 渲染依赖的状态
    // （深度关、混合开、混合函数、剔除关）。允许在没有绘制任何内容时调用；重复调用安全。
    //
    // 提交/绘制时机（M11 起）：DrawMesh 只做参数校验、有效性检查与入队，真正的 GPU 绘制
    // 发生在 EndScene（按 (mesh, texture) 分组；≥2 个实例走实例化管线，否则沿用逐物体路径）。
    // 这些语义同样适用于假想的未来渲染器（头文件注释以"DrawMesh 记录请求，EndScene 提交"为准）。
    virtual void EndScene() = 0;

    // 自动合批开关（M11）：默认开启；关闭后 EndScene 按提交顺序逐物体绘制（回归/对照基线）。
    // 默认实现为空操作，向后兼容没有合批概念的渲染器实现。
    virtual void SetBatching(bool enabled) { (void)enabled; }
    [[nodiscard]] virtual bool BatchingEnabled() const noexcept { return false; }

    // 可选渲染状态开关（默认空操作，保持既有行为）：供 UI 3D 使用。
    //   SetAlphaBlend(true)：绘制启用 alpha 混合；SetDepthWrite(false)：关闭深度写入（透明 UI）。
    // 约定在 BeginScene 之前调用（VK 下会按新状态重建管线缓存）。
    virtual void SetAlphaBlend(bool enabled) { (void)enabled; }
    virtual void SetDepthWrite(bool enabled) { (void)enabled; }

    // 设置本帧光照输入（M15.1）：LightStack 由 foundation/Lighting 组装，在 BeginScene 前调用；
    // 不调用（或 stackEnabled=false）等价于 M14 兼容默认光（0.28 + 0.72·N·L 常量方向光）。
    // 默认实现为空操作，保持旧渲染器实现兼容。
    virtual void SetLightStack(const LightStack& stack) { (void)stack; }

    // 每物体/每批本地光上限 K（M15.2）：GL 固定 3；VK 由设备 push constant 能力探测（4..7）。
    // 默认实现返回 3，保持旧渲染器兼容。
    [[nodiscard]] virtual u32 MaxLightsPerObject() const noexcept { return 3; }
    // 运行时覆盖 K：0 = 恢复后端默认；非 0 按 [1, MaxLightsPerObject] 钳制（验收观察 K 值效果用）。
    virtual void SetLightBudget(u32 maxLights) { (void)maxLights; }
    [[nodiscard]] virtual u32 LightBudget() const noexcept { return MaxLightsPerObject(); }

    // 阴影调试视图（M15.3.2）：开启后在本帧末尾以四象限显示 4 层级联深度图。
    // 默认空操作，旧渲染器实现兼容。
    virtual void SetDebugShadowView(bool enabled) { (void)enabled; }

    // 渲染调试视图档位（M15.6，RenderDebug.h）：Normals / Depth / Overdraw 走着色器诊断分支
    // 并跳过阴影/后处理；ShadowCascades / LightRanges 仅叠加可视化（由宿主绘制）。
    // 默认空操作（视作 Lit），旧渲染器实现兼容。
    virtual void SetRenderDebugView(RenderDebugView view) { (void)view; }
    [[nodiscard]] virtual RenderDebugView DebugView() const noexcept {
        return RenderDebugView::Lit;
    }

    // HDR + 后处理链（M15.5）：配置本帧的链描述（在 BeginScene 前调用；默认实现为空操作）。
    // enabled=false 保持旧 LDR 直渲染路径（逐位回归）；enabled=true 时 3D 场景先渲染进
    // 内部 HDR 目标（RGBA16F，可 MSAA 1/2/4），按 desc.order 执行后处理链，最后把 LDR 结果
    // 写回调用方当前绑定的渲染目标（present pass）。
    virtual void SetPostChain(const PostChainDesc& desc) { (void)desc; }

    [[nodiscard]] virtual const Renderer3DStats& Stats() const noexcept = 0;

    // 着色器/资源创建失败时为 false，此时所有绘制调用都是空操作。
    [[nodiscard]] virtual bool IsValid() const noexcept = 0;

protected:
    IRenderer3D() = default;
};

// 创建 3D 渲染器。meshShader 是 mesh.vert + mesh.frag 的源码（双轨由 ShaderLibrary 选择）。
// 失败返回 nullptr（原因写入日志），调用方可据此只降级 3D 层，不影响 2D 与引擎其余部分。
// 无实例化着色器版本：自动合批不可用（退化为逐物体绘制）。
[[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader);

// M11：同时传入 instancedShader（mesh_instanced.vert/.frag）以启用自动实例化合批。
// instancedShader 为空或缺 SPIR-V → 渲染器仍创建成功，但仅逐物体绘制并告警一次。
[[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(const ShaderSource& meshShader,
                                                           const ShaderSource& instancedShader);

// M15.3：阴影通道着色器（均由宿主经 ShaderLibrary 读文件后传入，render 层不读文件）。
//   shadowDepth：shadowdepth.vert/.frag（深度预通道，只写深度）
//   shadowDebug：shadowdebug.vert/.frag（四象限级联深度可视化）
// 任一项为空 → 渲染器仍创建成功，仅关闭对应功能（阴影/调试视图）并告警。
struct Renderer3DShadowShaders {
    const ShaderSource* depth = nullptr;
    const ShaderSource* debug = nullptr;
};

[[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(
    const ShaderSource& meshShader, const ShaderSource& instancedShader,
    const Renderer3DShadowShaders& shadowShaders);

// M15.5：后处理链着色器（prefilter/down/up/combine/tonemap/grading/fxaa/present）。
// 任一缺失 → 渲染器仍创建成功，仅关闭后处理链（SetPostChain(enabled) 退回旧路径）并告警。
[[nodiscard]] std::unique_ptr<IRenderer3D> CreateRenderer3D(
    const ShaderSource& meshShader, const ShaderSource& instancedShader,
    const Renderer3DShadowShaders& shadowShaders, const Renderer3DPostShaders& postShaders);

} // namespace gs
