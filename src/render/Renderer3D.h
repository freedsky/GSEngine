#pragma once

#include <cstddef>
#include <memory>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs {

class Camera3D;
class Mesh;
class ITexture;
struct ShaderSource;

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

    // 指定 UV 子矩形（归一化）的网格绘制：UI 3D 文本逐字形采样字体图集子区用。
    // 默认实现忽略 uvRect、回退到 DrawMesh（仍画整图）；GL / VK 后端均已覆盖实现。
    virtual void DrawMeshUV(const Mesh& mesh, const glm::mat4& model, const ITexture* texture,
                            const glm::vec4& tint, const Rect& uvRect) {
        (void)uvRect;
        DrawMesh(mesh, model, texture, tint);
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

} // namespace gs
