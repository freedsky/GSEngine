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
//     VKRenderer3D 一处（见 log/添加Vulkan图形库支持.md §27.5.4），且对透视/正交
//     两种投影一视同仁（修正矩阵乘在整个 ViewProjection 上）。
//
// 两种投影模式（M8.3，C1）：
//   - SetPerspective(fovY, near, far)：透视（默认），fovY 为垂直视场角（度）；
//   - SetOrthographic(halfHeight, near, far)：正交，halfHeight 为视口垂直方向的半高
//     （Unity orthographicSize 口径；宽 = 2 × halfHeight × aspect）。
//   两个 Set* 各自把模式切到自己；GetProjection 按当前模式分支。
//
// 朝向有两种给法（M8.3，C2）：
//   - 旧 API：SetPosition + SetTarget + SetUp（编辑器兜底相机仍在用）；
//   - 朝向注入：SetLookDir(dir, up)——供「位置 + quat 旋转」驱动的场景 Camera 组件用
//     （forward = quat * (0,0,-1)、up = quat * (0,1,0)）；调用 SetTarget 会切回旧模式。
//
// 默认值是一个能直接看到原点的第三人称视角：position (0, 2.5, 6)，target (0, 0, 0)，
// fovY 60°，near 0.1，far 100，aspect 16:9。
//
// 参数非法时钳制到安全范围并只告警一次（与 Camera2D 的 zoom 处理一致），
// 保证 GetView/GetProjection 永远返回有限矩阵，不会把 NaN 传进 GPU。
class Camera3D {
public:
    enum class Mode : u8 {
        Perspective,
        Orthographic,
    };

    Camera3D() = default;

    // ---- 位姿 ----
    // SetPosition 不改变朝向模式：透视/正交与 target/lookDir 各自独立。
    void SetPosition(const glm::vec3& position) noexcept { m_Position = position; }
    void SetTarget(const glm::vec3& target) noexcept {
        m_Target = target;
        m_UseLookDir = false; // 旧 API：显式 target 优先，退出朝向注入模式
    }
    void SetUp(const glm::vec3& up) noexcept { m_Up = up; }

    // 朝向注入（C2）：dir 为视线方向（从相机指向被看的方向），up 为上方向。
    // dir 归一化后存储；零向量/NaN 忽略并只告警一次（保留原朝向）。
    void SetLookDir(const glm::vec3& direction, const glm::vec3& up);

    [[nodiscard]] const glm::vec3& Position() const noexcept { return m_Position; }
    [[nodiscard]] const glm::vec3& Target() const noexcept { return m_Target; }
    [[nodiscard]] const glm::vec3& Up() const noexcept { return m_Up; }
    [[nodiscard]] bool UsesLookDir() const noexcept { return m_UseLookDir; }

    // ---- 投影 ----
    // fovYDegrees：垂直视场角（度），合法区间 (0, 180)；near > 0 且 far > near。
    void SetPerspective(float fovYDegrees, float nearPlane, float farPlane);
    // 正交：halfHeight = 视口垂直半高（> 0）；宽高比仍由 SetAspect/SetViewport 决定。
    void SetOrthographic(float halfHeight, float nearPlane, float farPlane);
    // 宽高比 = width / height；<= 0 时钳制为 1 并警告一次。
    void SetAspect(float aspect);
    // 用视口尺寸推导宽高比（渲染目标的高）。
    void SetViewport(Extent2D viewport);

    [[nodiscard]] Mode GetMode() const noexcept { return m_Mode; }
    [[nodiscard]] bool IsOrthographic() const noexcept { return m_Mode == Mode::Orthographic; }
    [[nodiscard]] float FovYDegrees() const noexcept { return m_FovYDegrees; }
    [[nodiscard]] float OrthoHalfHeight() const noexcept { return m_OrthoHalfHeight; }
    [[nodiscard]] float NearPlane() const noexcept { return m_Near; }
    [[nodiscard]] float FarPlane() const noexcept { return m_Far; }
    [[nodiscard]] float Aspect() const noexcept { return m_Aspect; }

    // ---- 矩阵（GL 约定）----
    [[nodiscard]] glm::mat4 GetView() const;
    [[nodiscard]] glm::mat4 GetProjection() const;
    [[nodiscard]] glm::mat4 GetViewProjection() const;
    [[nodiscard]] glm::mat4 GetInverseViewProjection() const;

    // 屏幕像素（左上原点、y 向下）→ 世界射线；沿用 GL 约定投影（不按后端翻转 NDC）。
    // 起点取近平面交点，方向为近→远归一化；视口非法/矩阵退化返回 false。
    [[nodiscard]] bool ScreenPointToRay(const glm::vec2& pixel, Extent2D viewportExtent,
                                        glm::vec3& outOrigin, glm::vec3& outDir) const;

private:
    // near/far 校验与钳制（两种投影共用；非法只告警一次）。
    void ApplyClipPlanes(float nearPlane, float farPlane);

    glm::vec3 m_Position{0.0f, 2.5f, 6.0f};
    glm::vec3 m_Target{0.0f, 0.0f, 0.0f};
    glm::vec3 m_Up{0.0f, 1.0f, 0.0f};

    // 朝向注入（SetLookDir）状态：为 true 时忽略 m_Target，视线方向取 m_LookDir。
    bool m_UseLookDir = false;
    glm::vec3 m_LookDir{0.0f, 0.0f, -1.0f};

    Mode m_Mode = Mode::Perspective;
    float m_FovYDegrees = 60.0f;
    float m_OrthoHalfHeight = 120.0f;
    float m_Near = 0.1f;
    float m_Far = 100.0f;
    float m_Aspect = 16.0f / 9.0f;
};

} // namespace gs
