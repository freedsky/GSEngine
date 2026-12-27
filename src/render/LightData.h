#pragma once

// 光照数据与 UBO 打包（M15.0，渲染层纯数据，不认识 Scene / 不碰 GPU 资源）。
//
// 设计口径（docs/光照渲染系统方案计划书.md §4.1）：
//   - LightData 固定 64 字节（4 个 vec4），UBO 友好、std140 布局无隐式填充；
//   - LightingUboData 是着色器 LightingBlock 的 CPU 镜像，全部成员为 vec4 数组/标量，
//     与 assets/shaders/{gl,vk}/mesh.frag 的 std140 块逐项对应；
//   - LightStack 是"一帧唯一光照输入"的语义结构（太阳 + ≤64 盏本地光静态库 + 天穹环境 + 雾）；
//   - stackEnabled == false 是 M14 逐位回归档：着色器走原常量表达式（0.28 + 0.72*ndl），
//     保证无光照组件的旧场景画面与 M14 完全一致。

#include <algorithm>
#include <array>
#include <cmath>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "render/RenderDebug.h"

namespace gs {

// 与着色器 u_LightDirType.w 的编码一致。
enum class LightType : int {
    Sun = 0,
    Point = 1,
    Spot = 2,
};

inline constexpr u32 kMaxLocalLights = 64;    // 静态光库容量（M15.2，场景本地光最多 64 盏）
inline constexpr u32 kMaxSelectedLights = 7;  // 每物体/每批最多选 K 盏（K <= 7）

// 阴影容量常量（M15.3）：主光 4 级联 + 聚光 8 层图集，双后端与着色器常量保持一致。
inline constexpr u32 kShadowCascadeCount = 4;
inline constexpr u32 kMaxSpotShadows = 8;
inline constexpr int kShadowCascadeResolution = 2048;
inline constexpr int kSpotShadowResolution = 512;

// 与 assets/shaders/{gl,vk}/mesh*.frag 的 LightingBlock 逐项对应（std140，5120 字节）：
// 本地光静态库 64 盏 + 太阳（独立字段，常驻）+ 环境/雾/相机/标志 + 阴影矩阵（M15.3）。
struct LightingUboData {
    glm::vec4 lightPosRange[kMaxLocalLights];       // xyz 位置，w 范围
    glm::vec4 lightDirType[kMaxLocalLights];        // xyz 指向光源方向，w 类型（LightType）
    glm::vec4 lightColorIntensity[kMaxLocalLights]; // rgb 颜色，w 强度
    glm::vec4 lightSpot[kMaxLocalLights];           // x cosInner, y cosOuter, z shadowSlot, w 0
    glm::vec4 sunPosRange;                          // 太阳（常驻），w 0
    glm::vec4 sunDirType;                           // xyz 指向光源方向，w Sun
    glm::vec4 sunColorIntensity;                    // rgb 颜色，w 强度
    glm::vec4 sunSpot;                              // x cosInner, y cosOuter, z shadowSlot, w 0
    glm::vec4 ambientSky[4];                        // [0] 天顶色，[1] 地平线色，[2] 地面色，[3] 保留
    glm::vec4 fogColorMode;                         // rgb 雾色，w 模式（0 无 / 1 线性 / 2 指数）
    glm::vec4 fogParams;                            // x 线性起点，y 线性终点，z 指数密度，w 深度调试归一化距离（M15.6）
    glm::vec4 cameraPosFlags;                       // xyz 相机位置，w 标志位
    glm::vec4 misc;                                 // x 环境强度，y 级联分界带调试，z 光库数量，w 调试视图（M15.6）
    // ---- M15.3 阴影（层级：GL 约定 z∈[-1,1]；VK 在渲染器写入前左乘剪裁修正并将 w 置 1）----
    glm::mat4 cascadeVP[kShadowCascadeCount];       // 4 级联光空间矩阵
    glm::vec4 cascadeSplits;                        // 各级联远平面（视空间深度）
    glm::vec4 cascadeBlend;                         // 各级联尾部混合带宽度
    glm::vec4 cameraForward;                        // xyz 相机前向（级联按视空间深度选择）
    glm::vec4 shadowParams;                         // x depthBias, y normalBias, z slopeBias, w z01 标志
    glm::mat4 spotVP[kMaxSpotShadows];              // 聚光阴影图集 8 层矩阵
};

static_assert(sizeof(LightingUboData) == 5120, "LightingUboData 必须保持 5120 字节");
static_assert(sizeof(glm::vec4) == 16, "vec4 必须是 16 字节");

// cameraPosFlags.w 位定义（与着色器 const 常数一致）。
inline constexpr u32 kLightFlagStackEnabled = 1u << 0;  // 1 = 非兼容路径（走 LightStack）
inline constexpr u32 kLightFlagFogEnabled = 1u << 1;    // 1 = 距离雾启用
inline constexpr u32 kLightFlagSunEnabled = 1u << 2;    // 1 = 太阳光有效
inline constexpr u32 kLightFlagAmbientSky = 1u << 3;    // 1 = 天穹三色环境光（否则常量）
inline constexpr u32 kLightFlagSunShadow = 1u << 4;     // 1 = 主光级联阴影有效（M15.3）
inline constexpr u32 kLightFlagSpotShadow = 1u << 5;    // 1 = 聚光阴影图集有效（M15.3）

struct LightData {
    glm::vec4 positionRange{0.0f, 0.0f, 0.0f, 0.0f};  // xyz 位置；w 范围（点/聚光）
    glm::vec4 directionType{0.0f, 0.0f, 1.0f, 0.0f};  // xyz 指向光源方向（单位向量）；w 类型
    glm::vec4 colorIntensity{1.0f, 1.0f, 1.0f, 1.0f}; // rgb 颜色；w 强度
    glm::vec4 spotParams{1.0f, 1.0f, -1.0f, 0.0f};    // x cosInner；y cosOuter；z shadowSlot(-1 无)

    [[nodiscard]] LightType Type() const noexcept {
        return static_cast<LightType>(static_cast<int>(directionType.w));
    }
    [[nodiscard]] glm::vec3 Position() const noexcept {
        return glm::vec3{positionRange.x, positionRange.y, positionRange.z};
    }
    [[nodiscard]] float Range() const noexcept { return positionRange.w; }
    [[nodiscard]] glm::vec3 ToLightDirection() const noexcept {
        return glm::vec3{directionType.x, directionType.y, directionType.z};
    }
    [[nodiscard]] glm::vec3 Color() const noexcept {
        return glm::vec3{colorIntensity.x, colorIntensity.y, colorIntensity.z};
    }
    [[nodiscard]] float Intensity() const noexcept { return colorIntensity.w; }
    [[nodiscard]] float CosInner() const noexcept { return spotParams.x; }
    [[nodiscard]] float CosOuter() const noexcept { return spotParams.y; }
    [[nodiscard]] int ShadowSlot() const noexcept { return static_cast<int>(spotParams.z); }
    // 选光 tie-breaker（M15.2）：存放在 spotParams.w（UBO 里着色器不使用该分量）。
    [[nodiscard]] int ImportanceBias() const noexcept {
        return static_cast<int>(std::lround(spotParams.w));
    }
};

static_assert(sizeof(LightData) == 64, "LightData 必须保持 64 字节");

[[nodiscard]] inline LightData MakeDirectionalLight(const glm::vec3& toLightDirection,
                                                    const glm::vec3& color, float intensity,
                                                    int shadowSlot = -1) {
    LightData light;
    const float length = glm::length(toLightDirection);
    const glm::vec3 dir =
        length > 1e-6f ? toLightDirection / length : glm::vec3{0.0f, 1.0f, 0.0f};
    light.directionType = glm::vec4{dir, static_cast<float>(LightType::Sun)};
    light.colorIntensity = glm::vec4{color, intensity};
    light.spotParams = glm::vec4{1.0f, 1.0f, static_cast<float>(shadowSlot), 0.0f};
    return light;
}

[[nodiscard]] inline LightData MakePointLight(const glm::vec3& position, float range,
                                              const glm::vec3& color, float intensity,
                                              int shadowSlot = -1, int importanceBias = 0) {
    LightData light;
    light.positionRange = glm::vec4{position, range};
    light.directionType = glm::vec4{0.0f, 0.0f, 0.0f, static_cast<float>(LightType::Point)};
    light.colorIntensity = glm::vec4{color, intensity};
    light.spotParams = glm::vec4{1.0f, 1.0f, static_cast<float>(shadowSlot),
                                 static_cast<float>(importanceBias)};
    return light;
}

[[nodiscard]] inline LightData MakeSpotLight(const glm::vec3& position,
                                             const glm::vec3& toLightDirection, float range,
                                             float cosInner, float cosOuter,
                                             const glm::vec3& color, float intensity,
                                             int shadowSlot = -1, int importanceBias = 0) {
    LightData light;
    const float length = glm::length(toLightDirection);
    const glm::vec3 dir =
        length > 1e-6f ? toLightDirection / length : glm::vec3{0.0f, 1.0f, 0.0f};
    light.positionRange = glm::vec4{position, std::max(range, 0.0001f)};
    light.directionType = glm::vec4{dir, static_cast<float>(LightType::Spot)};
    light.colorIntensity = glm::vec4{color, intensity};
    light.spotParams = glm::vec4{cosInner, cosOuter, static_cast<float>(shadowSlot),
                                 static_cast<float>(importanceBias)};
    return light;
}

// 天穹三色环境光（AmbientSky 无 CPU SH2 烘焙；强度进 misc.x）。
struct AmbientSky {
    glm::vec3 zenith{0.32f, 0.42f, 0.62f};
    glm::vec3 equator{0.38f, 0.42f, 0.50f};
    glm::vec3 ground{0.18f, 0.16f, 0.14f};
    float intensity = 1.0f;
};

enum class FogMode : int {
    None = 0,
    Linear = 1,
    Exponential = 2,
};

struct FogSettings {
    FogMode mode = FogMode::None;
    glm::vec3 color{0.50f, 0.54f, 0.62f};
    float start = 10.0f;
    float end = 60.0f;
    float density = 0.02f;
};

// 阴影输入（M15.3）：级联矩阵/分割/聚光矩阵/偏移参数。
// 矩阵均为 GL 约定；写入 UBO 时 VK 渲染器左乘剪裁修正并置 shadowParams.w = 1。
struct ShadowStack {
    bool sunShadowEnabled = false;   // 主光 castShadow（Assembler 填）
    bool spotShadowEnabled = false;  // 至少一盏聚光 castShadow（Assembler 填）
    u32 spotShadowCount = 0;
    // 默认单位阵：未调用 ApplyToLightStack（如 UI 渲染器 / 宿主漏配）时也不会把未初始化数据写进 UBO。
    std::array<glm::mat4, kShadowCascadeCount> cascadeVP{glm::mat4{1.0f}, glm::mat4{1.0f},
                                                         glm::mat4{1.0f}, glm::mat4{1.0f}};
    glm::vec4 cascadeSplits{0.0f};   // x..w = 级联 0..3 远平面（视空间深度）
    glm::vec4 cascadeBlend{0.0f};    // x..w = 级联 0..3 尾部混合带宽度
    std::array<glm::mat4, kMaxSpotShadows> spotVP{
        glm::mat4{1.0f}, glm::mat4{1.0f}, glm::mat4{1.0f}, glm::mat4{1.0f},
        glm::mat4{1.0f}, glm::mat4{1.0f}, glm::mat4{1.0f}, glm::mat4{1.0f}};
    float depthBias = 0.0012f;
    float slopeBias = 0.0025f;
    float normalBias = 0.02f;
    // M15.3.5 级联分界带可视化（宿主置位 → UBO misc.y → 着色器按级联平涂/混合带渐变）。
    bool cascadeDebugView = false;
};

// 一帧唯一光照输入（宿主经 Scene::CollectLights → LightingAssembler 组装后 SetLightStack）。
struct LightStack {
    LightData sun{};
    std::array<LightData, kMaxLocalLights> local{};
    u32 localCount = 0;

    bool stackEnabled = false;  // false = 兼容默认光（M14 逐位回归）
    bool hasSun = false;
    bool hasAmbientSky = false;
    AmbientSky ambient{};
    FogSettings fog{};
    ShadowStack shadows{};

    // M15.6 渲染调试（宿主设置，渲染器写入 UBO misc.w；render 层不感知编辑器）。
    RenderDebugView debugView = RenderDebugView::Lit;
    // Depth 调试视图的线性视深度归一化距离（越大越暗；默认 40m）。
    float debugDepthRange = 40.0f;
};

// 兼容默认光：逐项对齐 M14 mesh.frag 的常量（方向 (0.45,0.8,0.35) 归一化，
// 太阳强度 0.72，环境 0.28）。stackEnabled=false，着色器走原表达式。
[[nodiscard]] inline LightStack MakeLegacyLightStack() {
    LightStack stack;
    stack.stackEnabled = false;
    stack.hasSun = true;
    stack.sun = MakeDirectionalLight(glm::vec3{0.45f, 0.8f, 0.35f}, glm::vec3{1.0f, 1.0f, 1.0f},
                                     0.72f);
    stack.hasAmbientSky = false;
    stack.ambient.intensity = 0.28f;
    stack.localCount = 0;
    return stack;
}

// 把语义光照栈打包成 UBO 字节布局（着色器 LightingBlock）。
// 选光结果（每物体 K 盏索引）不在这里：它随批次通过逐 draw uniform / push constant 传入。
[[nodiscard]] inline LightingUboData BuildLightingUbo(const LightStack& stack,
                                                      const glm::vec3& cameraPosition,
                                                      const glm::vec3& cameraForward = glm::vec3{
                                                          0.0f, 0.0f, -1.0f}) {
    LightingUboData data{};
    for (u32 i = 0; i < kShadowCascadeCount; ++i) {
        data.cascadeVP[i] = glm::mat4{1.0f};
    }
    for (u32 i = 0; i < kMaxSpotShadows; ++i) {
        data.spotVP[i] = glm::mat4{1.0f};
    }
    for (u32 i = 0; i < kMaxLocalLights; ++i) {
        data.lightPosRange[i] = glm::vec4{0.0f};
        data.lightDirType[i] = glm::vec4{0.0f, 0.0f, 0.0f, static_cast<float>(LightType::Point)};
        data.lightColorIntensity[i] = glm::vec4{0.0f};
        data.lightSpot[i] = glm::vec4{1.0f, 1.0f, -1.0f, 0.0f};
    }
    data.ambientSky[0] = glm::vec4{stack.ambient.zenith, 0.0f};
    data.ambientSky[1] = glm::vec4{stack.ambient.equator, 0.0f};
    data.ambientSky[2] = glm::vec4{stack.ambient.ground, 0.0f};
    data.ambientSky[3] = glm::vec4{0.0f};

    u32 flags = 0;
    if (stack.stackEnabled) {
        flags |= kLightFlagStackEnabled;
    }
    if (stack.fog.mode != FogMode::None) {
        flags |= kLightFlagFogEnabled;
    }
    if (stack.hasSun) {
        flags |= kLightFlagSunEnabled;
    }
    if (stack.hasAmbientSky) {
        flags |= kLightFlagAmbientSky;
    }
    const bool sunShadow = stack.shadows.sunShadowEnabled && stack.hasSun &&
                           stack.shadows.cascadeSplits.w > 0.0f;
    if (sunShadow) {
        flags |= kLightFlagSunShadow;
    }
    if (stack.shadows.spotShadowEnabled && stack.shadows.spotShadowCount > 0) {
        flags |= kLightFlagSpotShadow;
    }

    if (stack.hasSun) {
        data.sunPosRange = stack.sun.positionRange;
        data.sunDirType = stack.sun.directionType;
        data.sunColorIntensity = stack.sun.colorIntensity;
        data.sunSpot = stack.sun.spotParams;
    } else {
        data.sunPosRange = glm::vec4{0.0f};
        data.sunDirType = glm::vec4{0.0f, 1.0f, 0.0f, static_cast<float>(LightType::Sun)};
        data.sunColorIntensity = glm::vec4{0.0f};
        data.sunSpot = glm::vec4{1.0f, 1.0f, -1.0f, 0.0f};
    }

    const u32 localCount = std::min(stack.localCount, kMaxLocalLights);
    for (u32 i = 0; i < localCount; ++i) {
        const LightData& light = stack.local[i];
        data.lightPosRange[i] = light.positionRange;
        data.lightDirType[i] = light.directionType;
        data.lightColorIntensity[i] = light.colorIntensity;
        data.lightSpot[i] = light.spotParams;
    }

    data.fogColorMode = glm::vec4{stack.fog.color, static_cast<float>(static_cast<int>(stack.fog.mode))};
    // fogParams.w：M15.6 Depth 调试视图的归一化距离（≥ 0.001，兼容旧场景默认 40m）。
    data.fogParams = glm::vec4{stack.fog.start, stack.fog.end, stack.fog.density,
                               stack.debugDepthRange > 0.001f ? stack.debugDepthRange : 40.0f};
    data.cameraPosFlags = glm::vec4{cameraPosition, static_cast<float>(flags)};
    // misc.w：M15.6 调试视图档位（RenderDebugView 编码，着色器 int(u_Misc.w + 0.5) 解析）。
    data.misc = glm::vec4{stack.ambient.intensity, stack.shadows.cascadeDebugView ? 1.0f : 0.0f,
                          static_cast<float>(localCount),
                          EncodeRenderDebugView(stack.debugView)};

    // 阴影数据（M15.3）：矩阵原样拷贝（GL 约定），VK 渲染器负责剪裁修正与 w=1。
    // 仅拷贝启用中的矩阵，未启用槽位保持单位阵（避免着色器误采样未初始化数据）。
    if (sunShadow) {
        for (u32 i = 0; i < kShadowCascadeCount; ++i) {
            data.cascadeVP[i] = stack.shadows.cascadeVP[i];
        }
    }
    if (stack.shadows.spotShadowEnabled && stack.shadows.spotShadowCount > 0) {
        const u32 spotCount = std::min(stack.shadows.spotShadowCount, kMaxSpotShadows);
        for (u32 i = 0; i < spotCount; ++i) {
            data.spotVP[i] = stack.shadows.spotVP[i];
        }
    }
    data.cascadeSplits = stack.shadows.cascadeSplits;
    data.cascadeBlend = stack.shadows.cascadeBlend;
    data.cameraForward = glm::vec4{cameraForward, 0.0f};
    data.shadowParams = glm::vec4{stack.shadows.depthBias, stack.shadows.normalBias,
                                  stack.shadows.slopeBias, 0.0f};
    return data;
}

} // namespace gs
