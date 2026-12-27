#pragma once

// 渲染调试视图与纯 CPU 辅助（M15.6，render 层纯数据，不碰 GPU、不认识场景/编辑器）。
//
// 六档调试视图（编辑器渲染设置浮窗单选，EditorSettings 持久化）：
//   Lit            ：正常完全受光渲染（默认，逐位保持既有画面）；
//   Normals        ：世界空间法线可视化（n * 0.5 + 0.5），跳过光照/雾/阴影/后处理；
//   Depth          ：线性视空间深度可视化（近白远黑，按 LightStack.debugDepthRange 归一）；
//   ShadowCascades ：正常受光 + 主光 4 级联深度四象限叠加（复用 SetDebugShadowView 通路）；
//   LightRanges    ：正常受光 + 全部场景光源范围线框（编辑器 DebugDraw3D 覆盖层）；
//   Overdraw       ：过绘制可视化：关闭深度测试/写、加性混合，每个片元叠一层固定亮度。
//
// 口径：
//   - 只有“受光绘制”（shader u_ReceiveLight >= 0.5）进入诊断着色分支；无光照自发光几何与
//     DebugDraw3D 线框（均走 DrawMeshUnlit）保持原色，不参与法线/深度/过绘制诊断；
//   - Normals / Depth / Overdraw 跳过阴影深度预通道与 HDR 后处理链（Overdraw 需直接加性
//     叠加到当前 LDR 目标上，后处理 tonemap 会破坏计数的线性含义）；
//   - ShadowCascades / LightRanges 不改变场景渲染本身，仅叠加可视化。
//   - 着色器通过 LightingBlock 的 u_Misc.w 读档位（BuildLightingUbo 写入），
//     Overdraw 的管线状态覆盖由 GL / VK 渲染器在 FlushPending 内逐 draw 完成。

#include "core/Types.h"

namespace gs {

enum class RenderDebugView : u8 {
    Lit = 0,
    Normals = 1,
    Depth = 2,
    ShadowCascades = 3,
    LightRanges = 4,
    Overdraw = 5,
};

inline constexpr u32 kRenderDebugViewCount = 6;

// Overdraw 每片元叠加的亮度（线性 LDR 空间；与 mesh*.frag 的 vec3(0.1) 保持一致）。
inline constexpr float kOverdrawFragmentContribution = 0.1f;

[[nodiscard]] inline bool IsRenderDebugViewValid(RenderDebugView view) noexcept {
    return static_cast<u32>(view) < kRenderDebugViewCount;
}

// 非法值回落 Lit。
[[nodiscard]] inline RenderDebugView NormalizeRenderDebugView(RenderDebugView view) noexcept {
    return IsRenderDebugViewValid(view) ? view : RenderDebugView::Lit;
}

// 由序列化整数（settings JSON）恢复；越界回落 Lit。
[[nodiscard]] inline RenderDebugView RenderDebugViewFromInt(int value) noexcept {
    if (value < 0 || static_cast<u32>(value) >= kRenderDebugViewCount) {
        return RenderDebugView::Lit;
    }
    return static_cast<RenderDebugView>(value);
}

// 着色器诊断分支档位（Normals / Depth / Overdraw）。
[[nodiscard]] inline bool IsShaderDebugView(RenderDebugView view) noexcept {
    return view == RenderDebugView::Normals || view == RenderDebugView::Depth ||
           view == RenderDebugView::Overdraw;
}

// 该视图是否跳过 HDR 后处理链（Normals / Depth / Overdraw 跳过；其余沿用户后处理配置）。
[[nodiscard]] inline bool DebugViewSuppressesPost(RenderDebugView view) noexcept {
    return IsShaderDebugView(view);
}

// 该视图是否跳过阴影深度预通道。
[[nodiscard]] inline bool DebugViewSuppressesShadow(RenderDebugView view) noexcept {
    return IsShaderDebugView(view);
}

// Overdraw：逐 draw 覆盖管线状态为「加性混合 + 关深度测试/写 + 关剔除」。
[[nodiscard]] inline bool DebugViewIsOverdraw(RenderDebugView view) noexcept {
    return view == RenderDebugView::Overdraw;
}

// 着色器 u_Misc.w 编码（int 转 float）。
[[nodiscard]] inline float EncodeRenderDebugView(RenderDebugView view) noexcept {
    return static_cast<float>(static_cast<u32>(NormalizeRenderDebugView(view)));
}

// 调试视图的中文名（日志/调试面板/报告共用）。
[[nodiscard]] inline const char* RenderDebugViewName(RenderDebugView view) noexcept {
    switch (view) {
        case RenderDebugView::Normals:
            return "法线";
        case RenderDebugView::Depth:
            return "深度";
        case RenderDebugView::ShadowCascades:
            return "阴影级联";
        case RenderDebugView::LightRanges:
            return "光源范围";
        case RenderDebugView::Overdraw:
            return "过绘制";
        case RenderDebugView::Lit:
        default:
            return "完全受光";
    }
}

} // namespace gs
