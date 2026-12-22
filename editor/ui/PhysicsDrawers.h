#pragma once

namespace gs::editor {

// 物理组件（M9.8）Inspector 绘制器与移除桥：Rigidbody2D/3D、Collider2D/3D、
// CharacterController2D/3D、PlatformMover2D/3D。由 PropertyRegistry::RegisterBuiltinDrawers() 调用。
void RegisterPhysicsDrawers();

} // namespace gs::editor
