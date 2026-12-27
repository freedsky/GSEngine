#include "editor/ui/LightingDrawers.h"

#include <algorithm>
#include <string>

#include "imgui.h"

#include "editor/ui/PropertyRegistry.h"
#include "editor/ui/Widgets.h"
#include "framework/AmbientLight.h"
#include "framework/Light.h"

namespace gs::editor {
namespace {

void DrawLight(Light& light, PropertyMode mode, PropertyDrawContext& ctx) {
    int typeIndex = static_cast<int>(light.type);
    const char* typeItems[] = {"sun（方向光）", "point（点光）", "spot（聚光）"};
    if (ImGui::Combo("类型", &typeIndex, typeItems, 3) && mode == PropertyMode::Edit) {
        light.type = static_cast<Light::Type>(std::clamp(typeIndex, 0, 2));
        if (light.type == Light::Type::Point) {
            light.castShadow = false;
        }
    }
    widgets::TrackEdit(ctx.edit);

    float color[3] = {light.color.r, light.color.g, light.color.b};
    if (ImGui::ColorEdit3("颜色", color) && mode == PropertyMode::Edit) {
        light.color = glm::vec3{color[0], color[1], color[2]};
    }
    widgets::TrackEdit(ctx.edit);

    float intensity = light.intensity;
    if (widgets::DragFloatRow("强度", &intensity, 0.05f, 0.0f, 100.0f, "%.2f") &&
        mode == PropertyMode::Edit) {
        light.intensity = intensity;
    }
    widgets::TrackEdit(ctx.edit);

    if (light.type == Light::Type::Sun) {
        widgets::HintText("方向光：沿实体本地 -Z 方向照射（方向取 Transform 旋转）");
    } else {
        float range = light.range;
        if (widgets::DragFloatRow("范围", &range, 0.1f, 0.001f, 1000.0f, "%.2f") &&
            mode == PropertyMode::Edit) {
            light.range = range;
        }
        widgets::TrackEdit(ctx.edit);
    }

    if (light.type == Light::Type::Spot) {
        float inner = light.spotInner;
        if (widgets::DragFloatRow("内锥半角 (°)", &inner, 0.5f, 0.0f, 89.0f, "%.1f") &&
            mode == PropertyMode::Edit) {
            light.spotInner = std::clamp(inner, 0.0f, 89.0f);
            light.spotOuter = std::max(light.spotOuter, light.spotInner);
        }
        widgets::TrackEdit(ctx.edit);

        float outer = light.spotOuter;
        if (widgets::DragFloatRow("外锥半角 (°)", &outer, 0.5f, 0.0f, 89.0f, "%.1f") &&
            mode == PropertyMode::Edit) {
            light.spotOuter = std::clamp(outer, light.spotInner, 89.0f);
        }
        widgets::TrackEdit(ctx.edit);
    }

    if (light.type == Light::Type::Sun || light.type == Light::Type::Spot) {
        bool castShadow = light.castShadow;
        if (ImGui::Checkbox("投射阴影", &castShadow) && mode == PropertyMode::Edit) {
            light.castShadow = castShadow;
        }
        widgets::TrackEdit(ctx.edit);
    } else {
        widgets::HintText("点光阴影本期不做（方案 §1.2 不做清单）");
    }

    int bias = light.importantBias;
    if (widgets::DragIntRow("选光偏置", &bias, 1, -100, 100) && mode == PropertyMode::Edit) {
        light.importantBias = bias;
    }
    widgets::TrackEdit(ctx.edit);
}

void DrawAmbientLight(AmbientLight& ambient, PropertyMode mode, PropertyDrawContext& ctx) {
    float zenith[3] = {ambient.skyZenith.r, ambient.skyZenith.g, ambient.skyZenith.b};
    if (ImGui::ColorEdit3("天顶色", zenith) && mode == PropertyMode::Edit) {
        ambient.skyZenith = glm::vec3{zenith[0], zenith[1], zenith[2]};
    }
    widgets::TrackEdit(ctx.edit);

    float equator[3] = {ambient.skyEquator.r, ambient.skyEquator.g, ambient.skyEquator.b};
    if (ImGui::ColorEdit3("地平线色", equator) && mode == PropertyMode::Edit) {
        ambient.skyEquator = glm::vec3{equator[0], equator[1], equator[2]};
    }
    widgets::TrackEdit(ctx.edit);

    float ground[3] = {ambient.skyGround.r, ambient.skyGround.g, ambient.skyGround.b};
    if (ImGui::ColorEdit3("地面色", ground) && mode == PropertyMode::Edit) {
        ambient.skyGround = glm::vec3{ground[0], ground[1], ground[2]};
    }
    widgets::TrackEdit(ctx.edit);

    float intensity = ambient.skyIntensity;
    if (widgets::DragFloatRow("天穹强度", &intensity, 0.02f, 0.0f, 8.0f, "%.2f") &&
        mode == PropertyMode::Edit) {
        ambient.skyIntensity = intensity;
    }
    widgets::TrackEdit(ctx.edit);

    int fogIndex = static_cast<int>(ambient.fogMode);
    const char* fogItems[] = {"none（无雾）", "linear（线性）", "exponential（指数）"};
    if (ImGui::Combo("雾模式", &fogIndex, fogItems, 3) && mode == PropertyMode::Edit) {
        ambient.fogMode = static_cast<AmbientLight::FogMode>(std::clamp(fogIndex, 0, 2));
    }
    widgets::TrackEdit(ctx.edit);

    if (ambient.fogMode != AmbientLight::FogMode::None) {
        float fogColor[3] = {ambient.fogColor.r, ambient.fogColor.g, ambient.fogColor.b};
        if (ImGui::ColorEdit3("雾色", fogColor) && mode == PropertyMode::Edit) {
            ambient.fogColor = glm::vec3{fogColor[0], fogColor[1], fogColor[2]};
        }
        widgets::TrackEdit(ctx.edit);

        if (ambient.fogMode == AmbientLight::FogMode::Linear) {
            float startEnd[2] = {ambient.fogStart, ambient.fogEnd};
            if (widgets::DragFloat2Row("雾起止距离", startEnd, 0.5f, 0.0f, 10000.0f, "%.1f") &&
                mode == PropertyMode::Edit) {
                ambient.fogStart = std::max(0.0f, startEnd[0]);
                ambient.fogEnd = std::max(ambient.fogStart + 0.0001f, startEnd[1]);
            }
            widgets::TrackEdit(ctx.edit);
        } else {
            float density = ambient.fogDensity;
            if (widgets::DragFloatRow("雾密度", &density, 0.001f, 0.0f, 10.0f, "%.4f") &&
                mode == PropertyMode::Edit) {
                ambient.fogDensity = density;
            }
            widgets::TrackEdit(ctx.edit);
        }
    }

    float exposure = ambient.exposure;
    if (widgets::DragFloatRow("曝光 EV 系数", &exposure, 0.02f, 0.01f, 16.0f, "%.2f") &&
        mode == PropertyMode::Edit) {
        ambient.exposure = exposure;
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("全场景唯一：取创建序最靠前的启用 AmbientLight（曝光在 HDR 链阶段生效）");
}

} // namespace

void RegisterLightingDrawers() {
    PropertyRegistry& registry = PropertyRegistry::Get();
    const std::string lightName{Light{}.TypeName()};
    const std::string ambientName{AmbientLight{}.TypeName()};
    registry.RegisterDrawer<Light>(lightName, &DrawLight);
    registry.RegisterDrawer<AmbientLight>(ambientName, &DrawAmbientLight);
    registry.RegisterRemove<Light>(lightName);
    registry.RegisterRemove<AmbientLight>(ambientName);
}

} // namespace gs::editor
