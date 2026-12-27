#include "foundation/Lighting/CascadedShadow.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

#include "render/Camera3D.h"

namespace gs {
namespace {

constexpr float kMinFarDistance = 0.05f;

glm::vec3 SafeLightUp(const glm::vec3& toLightDirection) {
    // 光轴与 Y 轴近乎平行时改用 Z 轴做上方向，避免 lookAt 退化。
    return std::abs(toLightDirection.y) > 0.99f ? glm::vec3{0.0f, 0.0f, 1.0f}
                                                : glm::vec3{0.0f, 1.0f, 0.0f};
}

glm::vec3 SafeNormalize(const glm::vec3& direction) {
    const float length = glm::length(direction);
    if (!(length > 1.0e-6f)) {
        return glm::vec3{0.0f, 1.0f, 0.0f};
    }
    return direction / length;
}

} // namespace

void CascadedShadow::ComputeSunCascades(const Camera3D& camera, const glm::vec3& toLightDirection,
                                       const ShadowSettings& settings, CascadeShadowData& out) {
    out = CascadeShadowData{};
    const float cameraNear = camera.NearPlane();
    const float cameraFar = camera.FarPlane();
    const float farZ =
        std::max(cameraNear + kMinFarDistance,
                 std::min(std::max(settings.maxDistance, cameraNear + kMinFarDistance), cameraFar));
    const float lambda = std::clamp(settings.splitLambda, 0.0f, 1.0f);

    // ---- 1) log-blend 切分：split[i] 为第 i 级联的远平面（视空间深度）----
    float splits[kShadowCascadeCount]{};
    float previous = cameraNear;
    for (u32 i = 0; i < kShadowCascadeCount; ++i) {
        const float p = static_cast<float>(i + 1) / static_cast<float>(kShadowCascadeCount);
        const float logSplit = cameraNear * std::pow(farZ / cameraNear, p);
        const float uniformSplit = cameraNear + (farZ - cameraNear) * p;
        float split = glm::mix(uniformSplit, logSplit, lambda);
        split = std::clamp(split, previous + 1.0e-3f, farZ);
        splits[i] = split;
        previous = split;
    }
    splits[kShadowCascadeCount - 1] = farZ;

    const float fraction = std::clamp(settings.blendFraction, 0.0f, 0.9f);
    float cascadeNear = cameraNear;
    for (u32 i = 0; i < kShadowCascadeCount; ++i) {
        out.splitNear[i] = cascadeNear;
        out.splits[i] = splits[i];
        out.blend[i] = (splits[i] - cascadeNear) * fraction;
        cascadeNear = splits[i];
    }

    // ---- 2) 相机/光源基 ----
    const glm::mat4 invView = glm::inverse(camera.GetView());
    const bool orthographic = camera.IsOrthographic();
    const float tanHalfFov = std::tan(glm::radians(camera.FovYDegrees()) * 0.5f);
    const float aspect = camera.Aspect();

    const glm::vec3 lightDir = SafeNormalize(toLightDirection);
    const glm::mat4 lightRotation =
        glm::lookAt(glm::vec3{0.0f}, -lightDir, SafeLightUp(lightDir));

    u32 cornerIndex = 0;
    cascadeNear = cameraNear;
    for (u32 i = 0; i < kShadowCascadeCount; ++i) {
        const float nearDepth = cascadeNear;
        const float farDepth = splits[i];
        cascadeNear = farDepth;

        // 子视锥 8 角点（世界空间）
        glm::vec3 corners[8];
        cornerIndex = 0;
        for (int zi = 0; zi < 2; ++zi) {
            const float depth = (zi == 0) ? nearDepth : farDepth;
            const float halfHeight = orthographic ? camera.OrthoHalfHeight() : tanHalfFov * depth;
            const float halfWidth = halfHeight * aspect;
            for (int yi = 0; yi < 2; ++yi) {
                for (int xi = 0; xi < 2; ++xi) {
                    const glm::vec3 viewPoint{(xi == 0) ? -halfWidth : halfWidth,
                                              (yi == 0) ? -halfHeight : halfHeight, -depth};
                    corners[cornerIndex++] = glm::vec3{invView * glm::vec4{viewPoint, 1.0f}};
                }
            }
        }

        // 包围球（世界空间）
        glm::vec3 center{0.0f};
        for (const glm::vec3& corner : corners) {
            center += corner;
        }
        center /= 8.0f;
        float radius = 0.0f;
        for (const glm::vec3& corner : corners) {
            radius = std::max(radius, glm::length(corner - center));
        }
        radius = std::max(radius, 0.001f);
        out.radius[i] = radius;

        // 光空间球心按 texel 网格吸附（静态稳定化的关键一步）
        const glm::vec3 centerLight = glm::vec3{lightRotation * glm::vec4{center, 1.0f}};
        const float texel = 2.0f * radius / static_cast<float>(kShadowCascadeResolution);
        const float snappedX = std::floor(centerLight.x / texel + 0.5f) * texel;
        const float snappedY = std::floor(centerLight.y / texel + 0.5f) * texel;
        const glm::mat4 lightView =
            glm::translate(glm::mat4{1.0f}, glm::vec3{-snappedX, -snappedY, -centerLight.z}) *
            lightRotation;

        // 包围球半径保证角点在 [-radius, radius]^2 内；深度按角点实际光空间 z 收紧，
        // 光沿 -Z 看，深度 = -z。
        float minZ = 1.0e30f;
        float maxZ = -1.0e30f;
        for (const glm::vec3& corner : corners) {
            const float z = (lightView * glm::vec4{corner, 1.0f}).z;
            minZ = std::min(minZ, z);
            maxZ = std::max(maxZ, z);
        }
        constexpr float kDepthMargin = 2.0f;
        // 正交投影允许负 near：球心在 z=0 后角点可跨到正 z（靠光源一侧），
        // 深度区间必须完整覆盖 [minZ, maxZ]，否则近侧角点会被裁出 NDC。
        const float nearPlane = -maxZ - kDepthMargin;
        const float farPlane = std::max(-minZ + kDepthMargin, nearPlane + 1.0f);
        out.viewProjection[i] =
            glm::ortho(-radius, radius, -radius, radius, nearPlane, farPlane) * lightView;
    }
}

glm::mat4 CascadedShadow::ComputeSpotMatrix(const glm::vec3& position,
                                            const glm::vec3& toLightDirection, float cosOuter,
                                            float range) {
    const glm::vec3 lightDir = SafeNormalize(toLightDirection);
    const float outerAngle = std::acos(std::clamp(cosOuter, -1.0f, 1.0f));
    const float fov = std::min(outerAngle * 2.0f * 1.02f + 0.02f, glm::radians(170.0f));
    const float farPlane = std::max(range, 0.1f);
    const float nearPlane = std::max(0.05f, farPlane * 0.01f);
    const glm::mat4 view = glm::lookAt(position, position - lightDir, SafeLightUp(lightDir));
    const glm::mat4 projection = glm::perspective(fov, 1.0f, nearPlane, farPlane);
    return projection * view;
}

void CascadedShadow::ApplyToLightStack(LightStack& stack, const Camera3D& camera,
                                       const ShadowSettings& settings) {
    stack.shadows.depthBias = std::max(settings.depthBias, 0.0f);
    stack.shadows.slopeBias = std::max(settings.slopeBias, 0.0f);
    stack.shadows.normalBias = std::max(settings.normalBias, 0.0f);
    if (!stack.hasSun) {
        for (auto& matrix : stack.shadows.cascadeVP) {
            matrix = glm::mat4{1.0f};
        }
        for (auto& matrix : stack.shadows.spotVP) {
            matrix = glm::mat4{1.0f};
        }
        stack.shadows.cascadeSplits = glm::vec4{0.0f};
        stack.shadows.cascadeBlend = glm::vec4{0.0f};
        return;
    }
    CascadeShadowData data;
    ComputeSunCascades(camera, stack.sun.ToLightDirection(), settings, data);
    stack.shadows.cascadeVP = data.viewProjection;
    stack.shadows.cascadeSplits = data.splits;
    stack.shadows.cascadeBlend = data.blend;
}

} // namespace gs
