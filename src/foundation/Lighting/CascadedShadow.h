#pragma once

// CascadedShadow（M15.3.1）：主方向光 4 级联阴影的纯数学 + 聚光阴影矩阵。
//
// 分层：foundation 层纯 CPU 服务，不认识 GPU 资源；只依赖 render 层数据（LightData / Camera3D）。
// 约定（docs/光照渲染系统方案计划书.md §4.5）：
//   - 切分：log 分布 + 4 级，blend 区间（尾部交叉淡出）；
//   - 静态稳定：级联包围球先按 texel 网格吸附球心再构造光空间正交矩阵，
//     相机平移只引起整 texel 的跳变（采样点相对纹素网格对齐不变），不闪；
//   - 输出矩阵为 GL 约定（NDC x/y ∈ [-1,1]，z ∈ [-1,1]）；VK 后端在写入 UBO / 阴影 pass
//     时左乘 VKRenderer3D 的剪裁修正矩阵（y 翻转 + z [0,1]），见 VKRenderer3D。
//   - 级联选择/混合由着色器按「视空间深度 = dot(worldPos - camPos, cameraForward)」进行。

#include <array>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/LightData.h"

namespace gs {

class Camera3D;

// 阴影运行时可调参数（编辑器滑条 → EditorSettings 持久化 → ApplyToLightStack）。
struct ShadowSettings {
    float maxDistance = 40.0f;    // 级联覆盖的最远视空间距离（受相机远平面钳制）
    float splitLambda = 0.75f;    // 0 = 均匀切分，1 = 对数切分
    float blendFraction = 0.10f;  // 每级联尾部混合带宽度占该级联深度跨度的比例
    float depthBias = 0.0012f;    // 阴影深度偏移（深度/NDC 单位）
    float slopeBias = 0.0025f;    // 斜率缩放偏移系数（面越斜偏移越大）
    float normalBias = 0.02f;     // 沿法线的世界空间偏移（抑制痤疮）
};

// 4 级联的计算结果（纯数据，可无头单测）。
struct CascadeShadowData {
    std::array<glm::mat4, kShadowCascadeCount> viewProjection{};  // 各级联光空间矩阵（GL 约定）
    glm::vec4 splits{0.0f};    // 各级联远平面（视空间深度，距相机）
    glm::vec4 blend{0.0f};     // 各级联尾部混合带宽度（视空间深度单位）
    std::array<float, kShadowCascadeCount> splitNear{};  // 各级联近平面（视空间深度）
    std::array<float, kShadowCascadeCount> radius{};     // 各级联光空间包围球半径
};

class CascadedShadow {
public:
    // 相机 + 太阳方向（指向光源，单位向量）→ 4 级联矩阵/分割/混合带。
    static void ComputeSunCascades(const Camera3D& camera, const glm::vec3& toLightDirection,
                                   const ShadowSettings& settings, CascadeShadowData& out);

    // 聚光阴影矩阵（GL 约定）：透视投影，视场角覆盖外锥并留余量，far = 射程。
    // cosOuter = 外锥半角的余弦（与 LightData::spotParams.y 同口径）。
    [[nodiscard]] static glm::mat4 ComputeSpotMatrix(const glm::vec3& position,
                                                     const glm::vec3& toLightDirection,
                                                     float cosOuter, float range);

    // 宿主每帧调用：把级联矩阵/分割/混合带与 bias 写入 LightStack.shadows。
    // 太阳阴影是否启用（sunShadowEnabled）由 LightingAssembler 按 castShadow 决定，这里不改它。
    static void ApplyToLightStack(LightStack& stack, const Camera3D& camera,
                                  const ShadowSettings& settings);
};

} // namespace gs
