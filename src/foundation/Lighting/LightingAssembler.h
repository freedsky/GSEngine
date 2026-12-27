#pragma once

// LightingAssembler（M15.0）：把 Scene 收集的 LightCollector 装配成 render 层的 LightStack。
//
// 分层：foundation 层纯 CPU 服务，不认识 GPU 资源，也不 include IRenderer3D；
// 依赖方向 framework(Scene) → foundation(LightCollector / Lighting) → render(LightData 纯数据)。
//
// 规则：
//   1. 场景没有任何启用的 Light / AmbientLight → 返回 MakeLegacyLightStack()
//      （stackEnabled=false，着色器走 M14 原常量表达式，逐位回归）；
//   2. 太阳：取创建序最靠前的启用 Sun；没有 Sun 时回退兼容默认太阳
//      （方向 (0.45,0.8,0.35)、白色、强度 0.72），保证有环境光/本地光的场景也有主光；
//   3. 本地光：启用的 Point/Spot 按创建序进入静态光库 LightStack.local（最多 64 盏）；
//   4. 环境：存在启用的 AmbientLight 时启用天穹三色 + 距离雾，否则不启用（兼容常量环境）。
#include "foundation/Lighting/LightCollector.h"
#include "render/LightData.h"

namespace gs {

class LightingAssembler {
public:
    [[nodiscard]] static LightStack Assemble(const LightCollector& collected);
};

} // namespace gs
