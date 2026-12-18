#pragma once

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs {

// 3D 透视相机。
//
// 坐标约定（与 Camera2D 的 2D 约定彼此独立）：
//   - 右手系、y 向上、相机看向 target；
//   - 投影遵循 OpenGL 约定：NDC x/y ∈ [-1, 1]，z ∈ [-1, 1]，深度越小越近；
//   - 矩阵计算**不在公共层按后端分支**：Vulkan 的 y 翻转 / z [0,1] 修正集中在
//     VKRenderer3D 一处（见 log/添加Vulkan图形库支持.md §27.5.4）。
//
// 默认值是一个能直接看到原点的第三人称视角：position (0, 2.5, 6)，target (0, 0, 0)，
// fovY 60°，near 0.1，far 100，aspect 16:9。
//
// 参数非法时钳制到安全范围并只告警一次（与 Camera2D 的 zoom 处理一致），
// 保证 GetView/GetProjection 永远返回有限矩阵，不会把 NaN 传进 GPU。
class Camera3D {
public:
    Camera3D() = default;

    // ---- 位姿 ----
    void SetPosition(const glm::vec3& position) noexcept { m_Position = position; }
    void SetTarget(const glm::vec3& target) noexcept { m_Target = target; }
    void SetUp(const glm::vec3& up) noexcept { m_Up = up; }

    [[nodiscard]] const glm::vec3& Position() const noexcept { return m_Position; }
    [[nodiscard]] const glm::vec3& Target() const noexcept { return m_Target; }
    [[nodiscard]] const glm::vec3& Up() const noexcept { return m_Up; }

    // ---- 投影 ----
    // fovYDegrees：垂直视场角（度），合法区间 (0, 180)；near > 0 且 far > near。
    // 越界会被钳制并只警告一次。
    void SetPerspective(float fovYDegrees, float nearPlane, float farPlane);
    // 宽高比 = width / height；<= 0 时钳制为 1 并警告一次。
    void SetAspect(float aspect);
    // 用视口尺寸推导宽高比（渲染目标的高）。
    void SetViewport(Extent2D viewport);

    [[nodiscard]] float FovYDegrees() const noexcept { return m_FovYDegrees; }
    [[nodiscard]] float NearPlane() const noexcept { return m_Near; }
    [[nodiscard]] float FarPlane() const noexcept { return m_Far; }
    [[nodiscard]] float Aspect() const noexcept { return m_Aspect; }

    // ---- 矩阵（GL 约定）----
    [[nodiscard]] glm::mat4 GetView() const;
    [[nodiscard]] glm::mat4 GetProjection() const;
    [[nodiscard]] glm::mat4 GetViewProjection() const;

private:
    glm::vec3 m_Position{0.0f, 2.5f, 6.0f};
    glm::vec3 m_Target{0.0f, 0.0f, 0.0f};
    glm::vec3 m_Up{0.0f, 1.0f, 0.0f};

    float m_FovYDegrees = 60.0f;
    float m_Near = 0.1f;
    float m_Far = 100.0f;
    float m_Aspect = 16.0f / 9.0f;
};

} // namespace gs
