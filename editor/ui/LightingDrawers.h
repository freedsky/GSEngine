#pragma once

namespace gs::editor {

// 光照组件（M15.0）Inspector 绘制器与移除桥：Light / AmbientLight。
// 由 PropertyRegistry::RegisterBuiltinDrawers() 调用。
void RegisterLightingDrawers();

} // namespace gs::editor
