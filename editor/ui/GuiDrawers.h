#pragma once

namespace gs::editor {

// 注册通用 UI 组件的 Inspector 绘制器与移除桥
// （UIRoot / UILayout / UIImage / UIText / UIButton / UIToggle / UIToggleGroup /
//  UISlider / UIStackLayout / UIScrollRect）。由 PropertyRegistry::RegisterBuiltinDrawers() 调用。
void RegisterGuiDrawers();

} // namespace gs::editor
