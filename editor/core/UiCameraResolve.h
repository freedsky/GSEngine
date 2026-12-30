#pragma once

// P3-E3：ScreenSpaceCamera 画布的目标相机解析（宿主侧规则）。
// 把 UIRoot::targetCamera 解析成 Camera3D 快照；GuiRender 只吃快照，不读场景 Camera 组件（分层铁律）。
//   targetCamera 为空：自动 Camera::FindActive；无可用相机 → Invalid。
//   targetCamera 指向不存在的实体（悬挂引用）：回落 Camera::FindActive（FallbackToActive）。
//   targetCamera 指向存在但非 Camera 或未激活：Invalid（不回落，避免误用另一台相机）。

#include "framework/Camera.h"
#include "framework/Entity.h"
#include "framework/Scene.h"
#include "framework/gui/GuiRender.h"
#include "framework/gui/UIRoot.h"

namespace gs::editor {

inline gui::UiCameraResolveResult ResolveUiCameraTarget(Scene& scene, EntityId targetCamera,
                                                        gui::UiCameraSnapshot& out) {
    const auto fill = [&out](Entity& cameraEntity, const Camera& camera) {
        camera.ApplyTo(out.camera, cameraEntity.transform.WorldMatrix());
    };
    if (!targetCamera.IsNull()) {
        Entity* entity = scene.Find(targetCamera);
        if (entity != nullptr) {
            if (!entity->active) {
                return gui::UiCameraResolveResult::Invalid;
            }
            const Camera* camera = entity->Get<Camera>();
            if (camera == nullptr) {
                return gui::UiCameraResolveResult::Invalid;
            }
            fill(*entity, *camera);
            return gui::UiCameraResolveResult::Ok;
        }
        // 悬挂引用：回落活动相机；连活动相机都没有才判定不可用。
        Entity* active = Camera::FindActive(scene);
        if (active == nullptr || !active->active) {
            return gui::UiCameraResolveResult::Invalid;
        }
        const Camera* camera = active->Get<Camera>();
        if (camera == nullptr) {
            return gui::UiCameraResolveResult::Invalid;
        }
        fill(*active, *camera);
        return gui::UiCameraResolveResult::FallbackToActive;
    }
    Entity* active = Camera::FindActive(scene);
    if (active == nullptr || !active->active) {
        return gui::UiCameraResolveResult::Invalid;
    }
    const Camera* camera = active->Get<Camera>();
    if (camera == nullptr) {
        return gui::UiCameraResolveResult::Invalid;
    }
    fill(*active, *camera);
    return gui::UiCameraResolveResult::Ok;
}

// 编辑器 3D 视图兜底：目标为空或悬挂且场景无可用相机时，改用视图相机（缩小预览，避免铺满遮挡）；
// 显式指向存在但非 Camera / 未激活实体仍判 Invalid（不回落，避免误用另一台相机）。
inline gui::UiCameraResolveResult ResolveUiCameraTargetOrFallback(
    Scene& scene, EntityId targetCamera, const Camera3D* fallbackViewCamera,
    gui::UiCameraSnapshot& out, float fallbackPreviewScale = 0.5f) {
    const gui::UiCameraResolveResult result = ResolveUiCameraTarget(scene, targetCamera, out);
    if (result != gui::UiCameraResolveResult::Invalid) {
        return result;
    }
    const bool dangling = !targetCamera.IsNull() && scene.Find(targetCamera) == nullptr;
    if (fallbackViewCamera != nullptr && (targetCamera.IsNull() || dangling)) {
        out.camera = *fallbackViewCamera;
        out.previewScale =
            (fallbackPreviewScale > 0.0f && fallbackPreviewScale <= 1.0f) ? fallbackPreviewScale
                                                                         : 1.0f;
        return gui::UiCameraResolveResult::Ok;
    }
    return result;
}

} // namespace gs::editor
