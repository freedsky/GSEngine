#include "framework/Camera.h"

#include <cmath>
#include <string>

#include "core/Log.h"
#include "framework/Components.h" // component_detail 读写辅助
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "render/Camera3D.h"

namespace gs {
namespace {

// 未识别的 projection 值 / 同优先级并列只告警一次：撤销重做或反复选相机时不刷屏。
bool g_LoggedUnknownProjection = false;
bool g_LoggedPriorityTie = false;

} // namespace

const char* Camera::ProjectionName(Projection projection) noexcept {
    switch (projection) {
        case Projection::Orthographic:
            return "orthographic";
        case Projection::Perspective:
        default:
            return "perspective";
    }
}

void Camera::ApplyTo(Camera3D& camera, const glm::mat4& worldMatrix) const {
    const glm::vec3 position{worldMatrix[3].x, worldMatrix[3].y, worldMatrix[3].z};
    // 世界矩阵的 -Z 列即相机朝向（Transform 的 quat 旋转把本地 (0,0,-1) 映射过去），
    // +Y 列为上方向。父级缩放让列长不为 1，这里重新归一化；
    // 缩放为 0 的退化矩阵用默认朝向兜底（与 Camera3D 的退化保护风格一致）。
    glm::vec3 forward{-worldMatrix[2].x, -worldMatrix[2].y, -worldMatrix[2].z};
    glm::vec3 up{worldMatrix[1].x, worldMatrix[1].y, worldMatrix[1].z};
    const float forwardLenSq = glm::dot(forward, forward);
    const float upLenSq = glm::dot(up, up);
    forward = (forwardLenSq > 1.0e-12f && std::isfinite(forwardLenSq))
                  ? forward / std::sqrt(forwardLenSq)
                  : glm::vec3{0.0f, 0.0f, -1.0f};
    up = (upLenSq > 1.0e-12f && std::isfinite(upLenSq)) ? up / std::sqrt(upLenSq)
                                                        : glm::vec3{0.0f, 1.0f, 0.0f};

    if (projection == Projection::Orthographic) {
        camera.SetOrthographic(orthoSize, nearPlane, farPlane);
    } else {
        camera.SetPerspective(fovY, nearPlane, farPlane);
    }
    camera.SetPosition(position);
    camera.SetLookDir(forward, up);
}

void Camera::ToJson(nlohmann::json& out) const {
    out["projection"] = ProjectionName(projection);
    out["fovY"] = fovY;
    out["near"] = nearPlane;
    out["far"] = farPlane;
    out["orthoSize"] = orthoSize;
    out["priority"] = priority;
    component_detail::WriteColor(out, "clearColor", clearColor);
}

bool Camera::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }

    const auto projectionIt = in.find("projection");
    if (projectionIt != in.end()) {
        if (projectionIt->is_string()) {
            const std::string value = projectionIt->get<std::string>();
            if (value == "perspective") {
                projection = Projection::Perspective;
            } else if (value == "orthographic") {
                projection = Projection::Orthographic;
            } else {
                if (!g_LoggedUnknownProjection) {
                    g_LoggedUnknownProjection = true;
                    GS_LOG_WARN("Camera: 未识别的 projection '{}'，已回落为 perspective", value);
                }
                projection = Projection::Perspective;
            }
        } else {
            if (!g_LoggedUnknownProjection) {
                g_LoggedUnknownProjection = true;
                GS_LOG_WARN("Camera: projection 字段不是字符串，已回落为 perspective");
            }
            projection = Projection::Perspective;
        }
    }

    component_detail::ReadFloat(in, "fovY", fovY);
    component_detail::ReadFloat(in, "near", nearPlane);
    component_detail::ReadFloat(in, "far", farPlane);
    component_detail::ReadFloat(in, "orthoSize", orthoSize);
    component_detail::ReadInt(in, "priority", priority);
    component_detail::ReadColor(in, "clearColor", clearColor);
    return true;
}

Entity* Camera::FindActive(Scene& scene) {
    Entity* bestEntity = nullptr;
    Camera* bestCamera = nullptr;
    int atBestPriority = 0; // 与当前最优同优先级的相机数量（>1 表示并列）

    scene.ForEachEntity([&](Entity& entity) {
        Camera* camera = entity.Get<Camera>();
        if (camera == nullptr) {
            return;
        }
        if (bestCamera == nullptr || camera->priority > bestCamera->priority) {
            bestEntity = &entity;
            bestCamera = camera;
            atBestPriority = 1;
            return;
        }
        if (camera->priority == bestCamera->priority) {
            ++atBestPriority;
            if (entity.order < bestEntity->order) {
                bestEntity = &entity;
                bestCamera = camera;
            }
        }
    });

    if (bestEntity == nullptr) {
        return nullptr;
    }
    if (atBestPriority > 1 && !g_LoggedPriorityTie) {
        g_LoggedPriorityTie = true;
        GS_LOG_WARN("Camera: 有 {} 台同优先级（priority={}）的相机，按创建序选择 '{}'（创建序 {}）",
                    atBestPriority, bestCamera->priority, bestEntity->name, bestEntity->order);
    }
    return bestEntity;
}

} // namespace gs
