#pragma once

// ---- Box2D 换算收口（§4.5）--------------------------------------------------
//
// 全引擎唯一允许出现 2D 像素 ↔ 米 换算的地方（上层只用 PhysicsSettings.h 的标定辅助函数）：
//   - 位置：像素 ÷ kPixelsPerMeter → 米，读出时 × 回去；
//   - 线速度/线冲量/力按同一标定统一换算（2D 密度质量在米制下自动推导，
//     玩法层只面对像素单位）；长度/半径走 ToB2Length/FromB2Length，力矩走 ToB2Torque；
//   - 法线是无量纲方向向量，不做像素缩放（FromB2Direction 直接透传）。
// 角度：Box2D 的 b2Rot 与 Transform 的 glm::rotate(+z) 使用同一旋转矩阵
// （y 向下的屏幕里正值 = 顺时针），M9.1 方向性探针已实测确认可直接传递。

#include <box2d/box2d.h>

#include <glm/glm.hpp>

#include "physics/PhysicsSettings.h"

namespace gs {

[[nodiscard]] inline b2Vec2 ToB2Position(const glm::vec2& position) noexcept {
    return b2Vec2{position.x / kPixelsPerMeter, position.y / kPixelsPerMeter};
}

[[nodiscard]] inline glm::vec2 FromB2Position(b2Vec2 position) noexcept {
    return glm::vec2{position.x * kPixelsPerMeter, position.y * kPixelsPerMeter};
}

[[nodiscard]] inline b2Pos ToB2Pos(const glm::vec2& position) noexcept {
    return b2Pos{static_cast<decltype(b2Pos::x)>(position.x / kPixelsPerMeter),
                 static_cast<decltype(b2Pos::y)>(position.y / kPixelsPerMeter)};
}

[[nodiscard]] inline glm::vec2 FromB2Pos(b2Pos position) noexcept {
    return glm::vec2{static_cast<float>(position.x) * kPixelsPerMeter,
                     static_cast<float>(position.y) * kPixelsPerMeter};
}

[[nodiscard]] inline b2Vec2 ToB2Linear(const glm::vec2& value) noexcept {
    return b2Vec2{value.x / kPixelsPerMeter, value.y / kPixelsPerMeter};
}

[[nodiscard]] inline glm::vec2 FromB2Linear(b2Vec2 value) noexcept {
    return glm::vec2{value.x * kPixelsPerMeter, value.y * kPixelsPerMeter};
}

[[nodiscard]] inline float ToB2Length(float pixels) noexcept {
    return pixels / kPixelsPerMeter;
}

[[nodiscard]] inline float FromB2Length(float meters) noexcept {
    return meters * kPixelsPerMeter;
}

// 力矩/角冲量量纲为 像素²（长度²），换算回米制需除以 kPixelsPerMeter²。
[[nodiscard]] inline float ToB2Torque(float torquePixelsSquared) noexcept {
    return torquePixelsSquared / (kPixelsPerMeter * kPixelsPerMeter);
}

[[nodiscard]] inline b2Rot ToB2Rotation(float radians) noexcept {
    return b2MakeRot(radians);
}

[[nodiscard]] inline float FromB2Rotation(b2Rot rotation) noexcept {
    return b2Rot_GetAngle(rotation);
}

[[nodiscard]] inline glm::vec2 FromB2Direction(b2Vec2 direction) noexcept {
    return glm::vec2{direction.x, direction.y};
}

} // namespace gs
