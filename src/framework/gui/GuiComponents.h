#pragma once

namespace gs::gui {

// 注册通用 UI 组件到 SceneSerializer（由 SceneSerializer::RegisterBuiltinComponents 调用）。
// 新增 UI 组件只需在这里补 Register<NewComponent>() 一行。
void RegisterGuiComponents();

} // namespace gs::gui
