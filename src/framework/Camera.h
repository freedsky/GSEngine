#pragma once

#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

class Camera3D; // ApplyTo 只传引用；完整定义在 Camera.cpp 里引入，避免组件头把 render 数学头带给所有包含者
class Scene;
class Entity;

// ---- Camera ------------------------------------------------------------------
// "把这个实体当成一台相机。" 与 render 层的 Camera2D/Camera3D（纯数学工具）分工：
//   - Camera2D / Camera3D 只算视图/投影矩阵，不知道场景与实体；
//   - Camera 组件是**场景数据**（可序列化）：投影模式、视场/正交尺寸、裁剪面、
//     清屏色、优先级；宿主把「活动相机实体」的世界矩阵（位置 + 朝向）注入 Camera3D。
// CameraTarget 语义不变，继续是「跟随谁」，与本组件无关。
//
// 宿主取相机策略（§3.3）：
//   - 场景里可有多个 Camera；取 priority 最大者；
//   - 同优先级取创建序（Entity::order）靠前者，并只告警一次；
//   - 场景里没有任何 Camera 组件 → FindActive 返回 nullptr，宿主用视图模式兜底相机
//     （保证 demo.scene 等 v1 场景行为不变）。
class Camera final : public Component {
public:
    enum class Projection : u8 {
        Perspective,
        Orthographic,
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "Camera"; }

    Projection projection = Projection::Perspective;
    float fovY = 60.0f;       // 垂直视场角（度），透视模式用
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
    float orthoSize = 120.0f; // 正交模式：视口垂直半高（Unity orthographicSize 口径）
    int priority = 0;         // 宿主取最大者
    glm::vec4 clearColor{0.10f, 0.11f, 0.13f, 1.0f};

    // 投影名 ⇄ 序列化字符串（"perspective" / "orthographic"）。
    // 未识别值由 FromJson 回落 Perspective + 告警一次（与 MeshRenderer.primitive 同风格）。
    [[nodiscard]] static const char* ProjectionName(Projection projection) noexcept;

    // 把本组件参数 + 实体世界矩阵写进 Camera3D：
    //   position = 世界矩阵平移列；forward = -Z 列归一化；up = +Y 列归一化
    //   （与 Transform 的 quat 旋转一致：本地 -Z 为相机朝向、+Y 为上）。
    // 不改宽高比（由宿主 SetViewport 决定）。
    void ApplyTo(Camera3D& camera, const glm::mat4& worldMatrix) const;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;

    // 宿主取相机策略（§3.3）：priority 最大；并列取创建序靠前并只告警一次。
    // 没有任何 Camera → nullptr。返回的 Entity* 归场景所有，调用方不释放。
    [[nodiscard]] static Entity* FindActive(Scene& scene);
};

} // namespace gs
