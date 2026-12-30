#include "render/Camera3D.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>

#include "core/Log.h"

namespace gs {
namespace {

// 持续性的非法参数只告警一次（每帧都会调用 GetViewProjection，不设标志会刷屏）。
bool g_LoggedFovClamp = false;
bool g_LoggedNearFarClamp = false;
bool g_LoggedAspectClamp = false;
bool g_LoggedDegenerateUp = false;
bool g_LoggedOrthoClamp = false;
bool g_LoggedLookDirDegenerate = false;

} // namespace

void Camera3D::SetPerspective(float fovYDegrees, float nearPlane, float farPlane) {
    // 写成 !(x > 0) 同时接住 NaN。
    if (!(fovYDegrees > 0.0f) || !(fovYDegrees < 180.0f)) {
        const float clamped = std::isfinite(fovYDegrees)
                                  ? glm::clamp(fovYDegrees, 1.0f, 179.0f)
                                  : 60.0f;
        if (!g_LoggedFovClamp) {
            g_LoggedFovClamp = true;
            GS_LOG_WARN("Camera3D: fovY={} 非法（应在 0~180 度之间），已钳制到 {}", fovYDegrees,
                        clamped);
        }
        m_FovYDegrees = clamped;
    } else {
        m_FovYDegrees = fovYDegrees;
    }

    m_Mode = Mode::Perspective;
    ApplyClipPlanes(nearPlane, farPlane);
}

void Camera3D::SetOrthographic(float halfHeight, float nearPlane, float farPlane) {
    if (!(halfHeight > 0.0f) || !std::isfinite(halfHeight)) {
        const float clamped = std::isfinite(halfHeight) ? glm::clamp(halfHeight, 0.01f, 1.0e6f)
                                                        : 120.0f;
        if (!g_LoggedOrthoClamp) {
            g_LoggedOrthoClamp = true;
            GS_LOG_WARN("Camera3D: 正交 halfHeight={} 非法（必须 > 0），已钳制到 {}", halfHeight,
                        clamped);
        }
        m_OrthoHalfHeight = clamped;
    } else {
        m_OrthoHalfHeight = halfHeight;
    }

    m_Mode = Mode::Orthographic;
    ApplyClipPlanes(nearPlane, farPlane);
}

void Camera3D::ApplyClipPlanes(float nearPlane, float farPlane) {
    float nearValue = nearPlane;
    float farValue = farPlane;
    if (!(nearValue > 0.0f)) {
        if (!g_LoggedNearFarClamp) {
            g_LoggedNearFarClamp = true;
            GS_LOG_WARN("Camera3D: near={} 非法（必须 > 0），已改为 0.1", nearPlane);
        }
        nearValue = 0.1f;
    }
    if (!(farValue > nearValue)) {
        if (!g_LoggedNearFarClamp) {
            g_LoggedNearFarClamp = true;
            GS_LOG_WARN("Camera3D: far={} 不大于 near={}，已改为 {}", farPlane, nearValue,
                        nearValue + 100.0f);
        }
        farValue = nearValue + 100.0f;
    }
    m_Near = nearValue;
    m_Far = farValue;
}

void Camera3D::SetLookDir(const glm::vec3& direction, const glm::vec3& up) {
    const float lengthSq = glm::dot(direction, direction);
    if (!(lengthSq > 1.0e-12f) || !std::isfinite(lengthSq)) {
        if (!g_LoggedLookDirDegenerate) {
            g_LoggedLookDirDegenerate = true;
            GS_LOG_WARN("Camera3D: SetLookDir 的 direction ({}, {}, {}) 为零或非法，已忽略",
                        direction.x, direction.y, direction.z);
        }
        return;
    }
    m_LookDir = direction / std::sqrt(lengthSq);
    m_Up = up;
    m_UseLookDir = true;
}

void Camera3D::SetAspect(float aspect) {
    if (!(aspect > 0.0f) || !std::isfinite(aspect)) {
        if (!g_LoggedAspectClamp) {
            g_LoggedAspectClamp = true;
            GS_LOG_WARN("Camera3D: aspect={} 非法（必须 > 0），已钳制为 1.0", aspect);
        }
        m_Aspect = 1.0f;
        return;
    }
    m_Aspect = aspect;
}

void Camera3D::SetViewport(Extent2D viewport) {
    if (viewport.IsEmpty()) {
        SetAspect(1.0f);
        return;
    }
    SetAspect(static_cast<float>(viewport.width) / static_cast<float>(viewport.height));
}

glm::mat4 Camera3D::GetView() const {
    // 朝向来源二选一：SetLookDir 注入的 (position, position + lookDir, up)
    // 或旧 API 的 (position, target, up)。之后统一走退化保护。
    const glm::vec3 viewTarget = m_UseLookDir ? (m_Position + m_LookDir) : m_Target;
    const glm::vec3 forward = viewTarget - m_Position;
    const float lengthSq = glm::dot(forward, forward);
    // 视线方向与 up 平行时 lookAt 的叉积为零 → 基向量全 NaN，画面直接消失。
    // 这里换成另一个正交轴兜底；只告警一次，调用方按日志修相机配置。
    const glm::vec3 side = glm::cross(forward, m_Up);
    if (!(lengthSq > 1.0e-12f) || !(glm::dot(side, side) > 1.0e-12f)) {
        if (!g_LoggedDegenerateUp) {
            g_LoggedDegenerateUp = true;
            GS_LOG_WARN("Camera3D: 视线方向 ({}, {}, {}) 退化为零或与 up ({}, {}, {}) 平行，使用备用 up 轴",
                        forward.x, forward.y, forward.z, m_Up.x, m_Up.y, m_Up.z);
        }
        if (!(lengthSq > 1.0e-12f)) {
            // position 与 target 重合：没有可用的朝向，退回单位矩阵（有限值，便于定位）。
            return glm::mat4(1.0f);
        }
        const glm::vec3 direction = forward / std::sqrt(lengthSq);
        const glm::vec3 fallbackUp = (std::abs(direction.z) < 0.9f)
                                         ? glm::vec3{0.0f, 0.0f, 1.0f}
                                         : glm::vec3{0.0f, 1.0f, 0.0f};
        return glm::lookAt(m_Position, viewTarget, fallbackUp);
    }
    return glm::lookAt(m_Position, viewTarget, m_Up);
}

glm::mat4 Camera3D::GetProjection() const {
    // 远平面取负：GLM 默认 GLM_FORCE_DEPTH_ZERO_TO_ONE 未开启，透视/正交矩阵都映射到 NDC z [-1,1]。
    // 这个宏绝不能全局开启，否则会同时改变 GL/2D 的深度约定（见 §27.5.4）。
    if (m_Mode == Mode::Orthographic) {
        const float halfWidth = m_OrthoHalfHeight * m_Aspect;
        return glm::ortho(-halfWidth, halfWidth, -m_OrthoHalfHeight, m_OrthoHalfHeight, m_Near,
                          m_Far);
    }
    return glm::perspective(glm::radians(m_FovYDegrees), m_Aspect, m_Near, m_Far);
}

glm::mat4 Camera3D::GetViewProjection() const {
    return GetProjection() * GetView();
}

glm::mat4 Camera3D::GetInverseViewProjection() const {
    return glm::inverse(GetViewProjection());
}

bool Camera3D::ScreenPointToRay(const glm::vec2& pixel, Extent2D viewportExtent,
                                glm::vec3& outOrigin, glm::vec3& outDir) const {
    if (viewportExtent.width <= 0 || viewportExtent.height <= 0) {
        return false;
    }
    const float ndcX =
        (pixel.x / static_cast<float>(viewportExtent.width)) * 2.0f - 1.0f;
    const float ndcY =
        1.0f - (pixel.y / static_cast<float>(viewportExtent.height)) * 2.0f;
    const glm::mat4 inverseVp = GetInverseViewProjection();
    glm::vec4 nearPoint = inverseVp * glm::vec4{ndcX, ndcY, -1.0f, 1.0f};
    glm::vec4 farPoint = inverseVp * glm::vec4{ndcX, ndcY, 1.0f, 1.0f};
    if (std::abs(nearPoint.w) < 1.0e-8f || std::abs(farPoint.w) < 1.0e-8f) {
        return false;
    }
    nearPoint /= nearPoint.w;
    farPoint /= farPoint.w;
    outOrigin = glm::vec3{nearPoint.x, nearPoint.y, nearPoint.z};
    const glm::vec3 delta{farPoint.x - nearPoint.x, farPoint.y - nearPoint.y,
                          farPoint.z - nearPoint.z};
    const float len = glm::length(delta);
    if (!(len > 1.0e-8f)) {
        return false;
    }
    outDir = delta / len;
    return true;
}

} // namespace gs
