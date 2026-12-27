#include "foundation/Lighting/LightingAssembler.h"

#include <algorithm>
#include <cmath>

#include "core/Log.h"
#include "foundation/Lighting/CascadedShadow.h"
#include "foundation/Lighting/LightCollector.h"
#include "render/LightData.h"

namespace gs {
namespace {

bool g_WarnedLocalOverflow = false;

bool AnyActiveComponent(const LightCollector& collected) {
    if (collected.ambient.present) {
        return true;
    }
    for (const LightSample& light : collected.lights) {
        if (light.active) {
            return true;
        }
    }
    return false;
}

} // namespace

LightStack LightingAssembler::Assemble(const LightCollector& collected) {
    if (!AnyActiveComponent(collected)) {
        return MakeLegacyLightStack();
    }

    LightStack stack;
    stack.stackEnabled = true;

    // ---- 太阳：首个启用的 Sun（创建序由 Scene::CollectLights 遍历顺序保证近似，
    //      这里显式按 order 取最小）----
    const LightSample* sun = nullptr;
    std::vector<const LightSample*> locals;
    for (const LightSample& light : collected.lights) {
        if (!light.active) {
            continue;
        }
        if (light.type == LightType::Sun) {
            if (sun == nullptr || light.order < sun->order) {
                sun = &light;
            }
        } else {
            locals.push_back(&light);
        }
    }

    if (sun != nullptr) {
        stack.hasSun = true;
        stack.sun = MakeDirectionalLight(sun->toLightDirection, sun->color, sun->intensity);
        // M15.3：主光级联矩阵由宿主在 BeginScene 前按相机调用 CascadedShadow::ApplyToLightStack 填；
        // 这里只决定「是否启用级联阴影」（castShadow）。
        stack.shadows.sunShadowEnabled = sun->castShadow;
    } else {
        // 有环境/本地光但没摆太阳：用兼容默认太阳，避免整个场景只剩环境光一片死黑。
        stack.hasSun = true;
        stack.sun = MakeDirectionalLight(glm::vec3{0.45f, 0.8f, 0.35f}, glm::vec3{1.0f, 1.0f, 1.0f},
                                         0.72f);
    }

    // ---- 本地光：按创建序稳定排序（同 order 保持收集序）----
    std::stable_sort(locals.begin(), locals.end(),
                     [](const LightSample* a, const LightSample* b) { return a->order < b->order; });
    if (locals.size() > kMaxLocalLights && !g_WarnedLocalOverflow) {
        g_WarnedLocalOverflow = true;
        GS_LOG_WARN("LightingAssembler: 本地光源 {} 盏超过静态光库上限 {}，多余部分被截断",
                    locals.size(), kMaxLocalLights);
    }
    stack.localCount = 0;
    // M15.3.4：聚光阴影图集（最多 8 层）。按创建序给 castShadow 的 Spot 分配层号并算矩阵；
    // 点光阴影本期不做（castShadow 组件已强制 false，这里再按类型兜底）。
    u32 spotShadowSlot = 0;
    for (const LightSample* light : locals) {
        if (stack.localCount >= kMaxLocalLights) {
            break;
        }
        LightData data;
        if (light->type == LightType::Spot) {
            int shadowSlot = -1;
            if (light->castShadow && spotShadowSlot < kMaxSpotShadows) {
                shadowSlot = static_cast<int>(spotShadowSlot);
                stack.shadows.spotVP[spotShadowSlot] = CascadedShadow::ComputeSpotMatrix(
                    light->position, light->toLightDirection, light->cosOuter, light->range);
                ++spotShadowSlot;
            }
            data = MakeSpotLight(light->position, light->toLightDirection, light->range,
                                 light->cosInner, light->cosOuter, light->color,
                                 light->intensity, shadowSlot, light->importantBias);
        } else {
            data = MakePointLight(light->position, light->range, light->color, light->intensity,
                                  -1, light->importantBias);
        }
        stack.local[stack.localCount++] = data;
    }
    stack.shadows.spotShadowCount = spotShadowSlot;
    stack.shadows.spotShadowEnabled = spotShadowSlot > 0;

    // ---- 环境与雾 ----
    if (collected.ambient.present) {
        stack.hasAmbientSky = true;
        stack.ambient = collected.ambient.sky;
        stack.fog = collected.ambient.fog;
    } else {
        stack.hasAmbientSky = false;
        // 没有 AmbientLight 组件：环境光走兼容常量 0.28（着色器 stack 路径按此值处理）。
        stack.ambient.intensity = 0.28f;
        stack.fog = FogSettings{};
    }
    return stack;
}

} // namespace gs
