#pragma once

// HDR + 后处理链的纯数据描述与 CPU 辅助函数（M15.5）。
//
// 分层约定：
//   - 本头文件不碰 GPU、不认识 GL / VK：GLRenderer3D 与 VKRenderer3D 各自读取同一份
//     PostChainDesc 执行同一条链（顺序 / 参数 / MSAA 档位完全一致，保证双后端画面一致）；
//   - 效果序列数据化（5.4）：desc.order 决定执行顺序，两后端按同一序列通用地执行
//     「读 A 写 B」全屏 pass，效果重排不需改渲染器代码；
//   - enabled == false 是旧路径档（逐位回归）：渲染器完全不建 HDR 目标、不走后处理。

#include <algorithm>
#include <array>
#include <cmath>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs {

struct ShaderSource;

// 后处理效果种类（枚举值同时作为 plan.steps 的元素）。
enum class PostEffectType : u8 {
    Bloom = 0,        // 亮部阈值 → 4 级降采样 → 4 级升采样合成（8 个全屏 pass）
    Tonemap = 1,      // ACES 近似曲线 + 曝光
    ColorGrading = 2, // lift / gamma / gain + vignette
    FXAA = 3,         // 简化 FXAA（luma 边缘搜索）
};

inline constexpr u32 kPostEffectTypeCount = 4;
inline constexpr u32 kBloomLevels = 4;                 // 1/2、1/4、1/8、1/16 四级降采样
inline constexpr u32 kBloomUpLevels = kBloomLevels - 1; // 3 级升采样合成目标
inline constexpr u32 kMaxPostChainSteps = 8;           // 序列最大长度（效果不重复，留余量）

// 单次 Bloom 的内部全屏 pass 数：prefilter(1) + down(3) + up(3) + combine(1) = 8。
inline constexpr u32 kBloomPassCount = 1 + (kBloomLevels - 1) + (kBloomLevels - 1) + 1;

struct BloomSettings {
    bool enabled = true;
    float threshold = 1.0f;  // 亮部阈值（HDR 线性空间；亮度 = max(r,g,b)）
    float softKnee = 0.5f;   // 软阈值宽度占 threshold 的比例 [0,1]（0 = 硬阈值）
    float intensity = 0.5f;  // 合成强度（output = scene + bloom * intensity）
};

struct TonemapSettings {
    bool enabled = true;
    float exposure = 1.0f;   // 线性曝光倍数 [0.01,16]（SceneViewPanel 由 AmbientLight.exposure 覆盖）
};

struct ColorGradingSettings {
    bool enabled = true;
    glm::vec3 lift{0.0f, 0.0f, 0.0f};    // 暗部偏移（加性）
    glm::vec3 gamma{1.0f, 1.0f, 1.0f};   // 中间调伽马（output = pow(x, 1/gamma)）
    glm::vec3 gain{1.0f, 1.0f, 1.0f};    // 亮部增益（乘性）
    float vignetteIntensity = 0.0f;      // 暗角强度 [0,1]（0 = 关闭）
    float vignetteSoftness = 0.5f;       // 暗角起始半径的位置（越大越平缓）[0,1]
};

struct FxaaSettings {
    bool enabled = true;
    float edgeThreshold = 0.125f; // luma 对比低于该值直接输出原像素 [0,1]
};

// 一帧后处理链配置（IRenderer3D::SetPostChain）。
struct PostChainDesc {
    bool enabled = false;   // 总开关：false = 旧 LDR 直渲染路径（逐位回归基线）
    int msaaSamples = 1;    // HDR 场景目标多重采样 1/2/4（仅链开启时生效）

    BloomSettings bloom{};
    TonemapSettings tonemap{};
    ColorGradingSettings grading{};
    FxaaSettings fxaa{};

    // 效果执行序列（数据化，可重排；重复项在 Sanitize 时去重保留首次出现）。
    std::array<PostEffectType, kMaxPostChainSteps> order{
        PostEffectType::Bloom, PostEffectType::Tonemap, PostEffectType::ColorGrading,
        PostEffectType::FXAA};
    u32 orderCount = kPostEffectTypeCount;
};

// 后处理着色器集合（均由宿主经 ShaderLibrary 读文件后传入，render 层不读文件）。
// prefilter/down/up/combine 属于 Bloom；tonemap/grading/fxaa 各 1 个；present 是链末尾
// 把结果写回调用方当前渲染目标的那一个。任一为空 → 渲染器关闭后处理链并告警。
struct Renderer3DPostShaders {
    const ShaderSource* prefilter = nullptr;
    const ShaderSource* down = nullptr;
    const ShaderSource* up = nullptr;
    const ShaderSource* combine = nullptr;
    const ShaderSource* tonemap = nullptr;
    const ShaderSource* grading = nullptr;
    const ShaderSource* fxaa = nullptr;
    const ShaderSource* present = nullptr;
};

// ---- CPU 辅助函数（纯逻辑，无头单测直接覆盖）----

// MSAA 采样数归一化：<2 → 1，2..3 → 2，>=4 → 4。
[[nodiscard]] inline int NormalizeMsaaSamples(int samples) noexcept {
    if (samples >= 4) {
        return 4;
    }
    if (samples >= 2) {
        return 2;
    }
    return 1;
}

[[nodiscard]] inline bool IsValidPostEffect(PostEffectType type) noexcept {
    return static_cast<u32>(type) < kPostEffectTypeCount;
}

[[nodiscard]] inline bool IsPostEffectEnabled(const PostChainDesc& desc, PostEffectType type) noexcept {
    switch (type) {
        case PostEffectType::Bloom:
            return desc.bloom.enabled;
        case PostEffectType::Tonemap:
            return desc.tonemap.enabled;
        case PostEffectType::ColorGrading:
            return desc.grading.enabled;
        case PostEffectType::FXAA:
            return desc.fxaa.enabled;
    }
    return false;
}

[[nodiscard]] inline float SanitizeFloat(float value, float lo, float hi, float fallback) noexcept {
    if (!std::isfinite(value)) {
        return fallback;
    }
    return std::clamp(value, lo, hi);
}

[[nodiscard]] inline glm::vec3 SanitizeVec3(const glm::vec3& value, float lo, float hi,
                                            const glm::vec3& fallback) noexcept {
    return glm::vec3{SanitizeFloat(value.x, lo, hi, fallback.x),
                     SanitizeFloat(value.y, lo, hi, fallback.y),
                     SanitizeFloat(value.z, lo, hi, fallback.z)};
}

// 参数钳制 + 序列清洗：两后端与编辑器读到的配置永远在安全范围。
[[nodiscard]] inline PostChainDesc SanitizePostChain(PostChainDesc desc) noexcept {
    desc.msaaSamples = NormalizeMsaaSamples(desc.msaaSamples);

    desc.bloom.threshold = SanitizeFloat(desc.bloom.threshold, 0.0f, 64.0f, 1.0f);
    desc.bloom.softKnee = SanitizeFloat(desc.bloom.softKnee, 0.0f, 1.0f, 0.5f);
    desc.bloom.intensity = SanitizeFloat(desc.bloom.intensity, 0.0f, 16.0f, 0.5f);

    desc.tonemap.exposure = SanitizeFloat(desc.tonemap.exposure, 0.01f, 16.0f, 1.0f);

    desc.grading.lift = SanitizeVec3(desc.grading.lift, -1.0f, 1.0f, glm::vec3{0.0f});
    desc.grading.gamma = SanitizeVec3(desc.grading.gamma, 0.05f, 8.0f, glm::vec3{1.0f});
    desc.grading.gain = SanitizeVec3(desc.grading.gain, 0.0f, 8.0f, glm::vec3{1.0f});
    desc.grading.vignetteIntensity =
        SanitizeFloat(desc.grading.vignetteIntensity, 0.0f, 1.0f, 0.0f);
    desc.grading.vignetteSoftness =
        SanitizeFloat(desc.grading.vignetteSoftness, 0.0f, 1.0f, 0.5f);

    desc.fxaa.edgeThreshold = SanitizeFloat(desc.fxaa.edgeThreshold, 0.0f, 1.0f, 0.125f);

    // 顺序数组：截断到上限 → 丢弃非法项 → 重复项只保留首次出现。
    std::array<PostEffectType, kMaxPostChainSteps> cleaned{};
    u32 written = 0;
    const u32 limit = std::min(desc.orderCount, kMaxPostChainSteps);
    for (u32 i = 0; i < limit; ++i) {
        const PostEffectType type = desc.order[i];
        if (!IsValidPostEffect(type)) {
            continue;
        }
        bool duplicate = false;
        for (u32 j = 0; j < written; ++j) {
            if (cleaned[j] == type) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            cleaned[written++] = type;
        }
    }
    desc.order = cleaned;
    desc.orderCount = written;
    return desc;
}

// 一份链执行计划：按 order 展开「启用中的效果」，并给出全屏 pass 总数（含末尾 present）。
struct PostChainPlan {
    std::array<PostEffectType, kMaxPostChainSteps> steps{};
    u32 count = 0;
    u32 passCount = 0;
};

[[nodiscard]] inline PostChainPlan BuildPostChainPlan(const PostChainDesc& raw) noexcept {
    PostChainPlan plan;
    const PostChainDesc desc = SanitizePostChain(raw);
    if (!desc.enabled) {
        return plan; // 关链：0 步、0 pass（旧路径逐位回归）
    }
    plan.passCount = 1; // 末尾 present
    for (u32 i = 0; i < desc.orderCount; ++i) {
        const PostEffectType type = desc.order[i];
        if (!IsPostEffectEnabled(desc, type)) {
            continue;
        }
        plan.steps[plan.count++] = type;
        plan.passCount += (type == PostEffectType::Bloom) ? kBloomPassCount : 1;
    }
    return plan;
}

// 链开启时执行的效果步数（不含 present）。
[[nodiscard]] inline u32 PostChainStepCount(const PostChainDesc& desc) noexcept {
    return BuildPostChainPlan(desc).count;
}

// 链的全屏 pass 总数（含 present；关链 = 0）。
[[nodiscard]] inline u32 PostChainPassCount(const PostChainDesc& desc) noexcept {
    return BuildPostChainPlan(desc).passCount;
}

// Bloom 第 level 级（0..3）的目标分辨率：每级 2× 降采样，最小 1。
[[nodiscard]] inline int BloomLevelExtent(int baseExtent, u32 level) noexcept {
    const int divisor = 1 << static_cast<int>(std::min(level, kBloomLevels - 1));
    return std::max(1, baseExtent / divisor);
}

// ACES 近似曲线（Narkowicz）的 CPU 参考实现，与 post_tonemap.frag 逐表达式一致（单测对拍用）。
[[nodiscard]] inline glm::vec3 AcesTonemap(const glm::vec3& x) noexcept {
    constexpr float a = 2.51f;
    constexpr float b = 0.03f;
    constexpr float c = 2.43f;
    constexpr float d = 0.59f;
    constexpr float e = 0.14f;
    const auto curve = [](float v) noexcept {
        const float mapped = (v * (a * v + b)) / (v * (c * v + d) + e);
        return std::clamp(mapped, 0.0f, 1.0f);
    };
    return glm::vec3{curve(x.r), curve(x.g), curve(x.b)};
}

} // namespace gs
