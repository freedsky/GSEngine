#pragma once

// 轻量材质描述（M15.4）：把「管线状态」从渲染器全局开关下沉为逐 draw 数据。
// 不是完整 Material 资产系统（无 UBO 句柄 / 变体句柄 / 贴图槽），只承载本期三队列与 alpha test：
//   - PipelineState：blend / depthTest / depthWrite / cull —— VK 管线缓存 key 与 GL 状态机同源；
//   - alphaTest + alphaCutoff：片段 discard 阈值（着色器 uniform，<0 表示关闭）；
//   - 队列归属由 ClassifyQueue 统一判定（不透明 / 遮罩 / 半透明三队列）。

#include "core/Types.h"

namespace gs {

// 混合模式。
//   Opaque     ：关闭混合（不透明队列）；
//   AlphaBlend ：SRC_ALPHA / ONE_MINUS_SRC_ALPHA（半透明队列，按视深度排序，深度只测不写）；
//   Additive   ：SRC_ALPHA / ONE（叠加特效，半透明队列）。
enum class BlendMode : u8 {
    Opaque = 0,
    AlphaBlend = 1,
    Additive = 2,
};

// 面剔除。默认 None 与既有渲染器「两侧可见」一致；Back 可用于封闭实体 / 性能对照。
enum class FaceCull : u8 {
    None = 0,
    Back = 1,
    Front = 2,
};

// 管线状态：GL 逐 draw 直接设置；VK 是图形管线缓存 key 的组成部分。
struct PipelineState {
    BlendMode blend = BlendMode::Opaque;
    bool depthTest = true;
    bool depthWrite = true;
    FaceCull cull = FaceCull::None;

    [[nodiscard]] constexpr bool operator==(const PipelineState& other) const noexcept {
        return blend == other.blend && depthTest == other.depthTest &&
               depthWrite == other.depthWrite && cull == other.cull;
    }
    [[nodiscard]] constexpr bool operator!=(const PipelineState& other) const noexcept {
        return !(*this == other);
    }
};

// 渲染队列（三队列，M15.4）：
//   Opaque      ：不透明，深度写，可参与实例化合批；
//   AlphaTest   ：遮罩（discard），与不透明同一 pass、不参与实例化（逐物体绘制）；
//   Translucent ：半透明，视深度排序 + 深度只测不写，逐物体绘制。
enum class RenderQueue : u8 {
    Opaque = 0,
    AlphaTest = 1,
    Translucent = 2,
};

// 轻量材质描述。
struct MaterialDesc {
    PipelineState state{};
    bool alphaTest = false;     // true = fragment 中按 alphaCutoff 做 discard
    float alphaCutoff = 0.5f;   // 阈值 [0,1]；未开启 alphaTest 时着色器收到 -1（关闭）
    // 预留（M16）：lightmap 贴图槽 / uv1 / 探针索引等字段位。

    [[nodiscard]] constexpr bool operator==(const MaterialDesc& other) const noexcept {
        return state == other.state && alphaTest == other.alphaTest &&
               alphaCutoff == other.alphaCutoff;
    }
    [[nodiscard]] constexpr bool operator!=(const MaterialDesc& other) const noexcept {
        return !(*this == other);
    }
};

// 是否走半透明队列（混合开启）。
[[nodiscard]] constexpr bool IsTranslucent(const MaterialDesc& material) noexcept {
    return material.state.blend != BlendMode::Opaque;
}

// 队列归属：半透明优先（遮罩 + 混合无定义，按半透明处理）；不透明再分是否遮罩。
[[nodiscard]] constexpr RenderQueue ClassifyQueue(const MaterialDesc& material) noexcept {
    if (IsTranslucent(material)) {
        return RenderQueue::Translucent;
    }
    return material.alphaTest ? RenderQueue::AlphaTest : RenderQueue::Opaque;
}

// 着色器里的 alpha 阈值约定：未开启 alphaTest 传 -1（关闭）；开启时钳到 [0,1]。
[[nodiscard]] inline float ShaderAlphaCutoff(const MaterialDesc& material) noexcept {
    if (!material.alphaTest) {
        return -1.0f;
    }
    if (material.alphaCutoff < 0.0f) {
        return 0.0f;
    }
    if (material.alphaCutoff > 1.0f) {
        return 1.0f;
    }
    return material.alphaCutoff;
}

} // namespace gs
