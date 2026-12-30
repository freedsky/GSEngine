#pragma once

#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Entity.h"

namespace gs {
class Event;
class Scene;
class Camera2D;
class Camera3D;
} // namespace gs

namespace gs::gui {

// 宿主注入的当前世界指针来源（3D 用相机射线，2D 用世界反投影；空 = 旧 Overlay-only）。
struct UiWorldPointerSource {
    const Camera3D* camera3d = nullptr;
    const Camera2D* camera2d = nullptr;
};

// UISystem：UI 帧级输入路由与交互状态（事件系统角色）。
//
// 设计约束（方案 4.12 / 4.15）：
//   - 只路由不翻译：宿主喂原始引擎事件与视口坐标指针，UISystem 不读 InputAction 配置；
//   - 不跨帧缓存 Entity*/Component*：内部只存 EntityId 世代句柄，场景重载/停止播放
//     由宿主调用 Reset() 清空；每次事件都按当前布局重新解析命中链；
//   - 视口像素尺寸由宿主在每帧渲染 UI 前通过 BeginFrame 注入（framework 不查窗口）。
class UISystem {
public:
    UISystem() = delete;

    // 注入本帧 UI 的屏幕空间视口（像素）。RenderUI / UpdateLayout / 命中换算都以它为准。
    static void BeginFrame(const Extent2D& viewport);

    // 宿主每帧/播放态注入世界指针来源；Reset() 清空。不缓存相机指针跨帧。
    static void SetWorldPointerSource(const UiWorldPointerSource& source);

    // 清空视口与全部交互状态（hover/press/focus/命中链/指针快照/指针来源）。
    // 停止播放、场景重载、切换场景时调用。
    static void Reset();

    [[nodiscard]] static const Extent2D& Viewport() noexcept;

    // 路由一条原始输入事件。pointerViewportPx 为鼠标在 UI 视口像素空间（左上原点、y 向下）
    // 的位置；传 nullptr 时 MouseMoved 用事件坐标，其余鼠标事件沿用上次记录的指针位置。
    // 返回 true 表示事件被 UI 消费，宿主应吞掉（不再传给世界层）。
    static bool HandleEvent(Scene& scene, Event& event,
                            const glm::vec2* pointerViewportPx = nullptr);

    // ---- 状态查询（游戏层世界输入门控 / 测试 / 组件绘制）----
    [[nodiscard]] static bool IsPointerOverUI() noexcept;
    [[nodiscard]] static bool HasPointerCapture() noexcept;
    [[nodiscard]] static bool IsPointerDown() noexcept;

    [[nodiscard]] static bool IsHovered(EntityId id) noexcept;
    [[nodiscard]] static bool IsPressed(EntityId id) noexcept;
    [[nodiscard]] static bool IsFocused(EntityId id) noexcept;

    [[nodiscard]] static EntityId HoveredEntity() noexcept;
    [[nodiscard]] static EntityId PressedEntity() noexcept;
    [[nodiscard]] static EntityId FocusedEntity() noexcept;

    [[nodiscard]] static const glm::vec2& PointerPosition() noexcept;
    // 最近一次事件解析出的命中链（最上层优先，元素只含可视/交互表面）。
    [[nodiscard]] static const std::vector<EntityId>& HitChain() noexcept;
};

} // namespace gs::gui
