#pragma once

#include <cstddef>
#include <memory>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/Sprite.h"

namespace eva {

class Camera2D;
struct ShaderSource;

// 一帧的渲染统计。BeginScene 时清零，EndScene 后为最终值。
// 这些数字是 M2.6 压测的判据：drawCalls 应该 ≈ 可见纹理数，而不是精灵数。
struct Renderer2DStats {
    std::size_t drawCalls = 0;      // 实际调用 glDrawElements 的次数
    std::size_t quadCount = 0;      // 本帧提交的四边形数
    std::size_t textureBinds = 0;   // 真实的 glBindTexture 次数（相同纹理不重复绑）
};

// 2D 渲染器：把 Sprite 变成 GPU 上的三角形，并尽量合并 draw call。
//
// 职责边界：
//   - 认识 Shader / Texture / VAO，但**不读文件**——着色器源码由调用方传入
//     （M1.4 的分层约定：render 不碰 assets）；
//   - 不持有相机，只在 BeginScene 里取出投影矩阵；
//   - 内部持有 SpriteBatch，容量满时自己 Flush 后继续，调用方不需要关心。
//
// 使用流程：
//   renderer.BeginScene(camera);
//   renderer.DrawSprite(sprite);
//   renderer.DrawQuad({10,10}, {200,20}, color);
//   renderer.EndScene();     // 真正发出 draw call 的地方
//
// 坐标：世界单位、y 向下、position 是精灵中心（与 Sprite 一致）。
class IRenderer2D {
public:
    virtual ~IRenderer2D() = default;

    IRenderer2D(const IRenderer2D&) = delete;
    IRenderer2D& operator=(const IRenderer2D&) = delete;

    // 开始一帧：记录相机矩阵、清空批次与统计。
    // 允许在 EndScene 之前重复调用（例如渲染到多个目标），
    // 但每次都会丢弃尚未 Flush 的内容——不要在中途 BeginScene。
    virtual void BeginScene(const Camera2D& camera) = 0;

    // 提交一个精灵。texture 为空时按纯色四边形处理（等价于 DrawQuad）。
    // 返回 void：容量满时内部会自动 Flush，不会丢精灵，也不需要调用方重试。
    virtual void DrawSprite(const Sprite& sprite) = 0;

    // 画一个纯色矩形（血条、遮罩、调试框）。
    // center/size 是世界单位；内部用一张 1×1 白纹理，所以它进的是同一条管线，
    // 也能和贴图精灵一起合批（只要纹理相同——这里永远相同）。
    // layer/order 与 Sprite 同义：覆盖层请显式给一个较高的 layer，
    // 否则它会和普通精灵按同一优先级排序（排序键里纹理优先于 y，白纹理可能被排到前面）。
    virtual void DrawQuad(const glm::vec2& center, const glm::vec2& size,
                          const glm::vec4& color, u8 layer = 0,
                          u16 order = 0) = 0;

    // 申请一段本帧内不会与其它申请重叠的 order 区间 [base, base + count)。
    //
    // 为什么由渲染器分配，而不是让调用方自己传 order：
    // 排序键是 layer | order | textureSlot | y | sequence，y 取精灵**中心**。
    // 一次绘制要提交很多四边形时（典型：文本逐字），它们必须各自拿到不同的
    // order 才能压住 y 这个次级键，否则同行的字会被 y 重排。而 order 只在一个
    // 场景内有意义，边界只有渲染器自己知道（BeginScene 重置）。
    //
    // 让调用方各自从 0 开始算偏移，两个不同图集的文本就会撞在同一段 order 上：
    // 归并后每个 order 值下都同时出现两张纹理 → 按纹理反复切批 →
    // draw call 变成「2 × 最长一次绘制的四边形数」。
    //
    // 超限（累计超过 0xFFFF）时夹住并只告警一次；一个批次最多 16384 个四边形，
    // 正常场景用不到这个量级。
    //
    // 语义保证：分配到的区间一定排在**本场景已提交过的所有 order 之后**，
    // 所以「后画的盖住先画的」这条直觉不会被自动分配的 order 打破。
    virtual u16 AllocateOrderRange(u16 count) = 0;

    // 结束一帧：排序 → 上传顶点 → 逐纹理绘制 → 清空批次。
    // 这是唯一真正产生 draw call 的函数；在此之前没有任何 GPU 提交。
    virtual void EndScene() = 0;

    [[nodiscard]] virtual const Renderer2DStats& Stats() const noexcept = 0;

    // 着色器/缓冲创建失败时为 false，此时所有绘制调用都是空操作。
    [[nodiscard]] virtual bool IsValid() const noexcept = 0;

protected:
    IRenderer2D() = default;
};

// 创建 2D 渲染器。spriteShader 是 sprite.vert + sprite.frag 的源码。
// 失败返回 nullptr（原因写入日志），调用方可据此退回"只清屏"的降级路径。
[[nodiscard]] std::unique_ptr<IRenderer2D> CreateRenderer2D(
    const ShaderSource& spriteShader);

} // namespace eva
