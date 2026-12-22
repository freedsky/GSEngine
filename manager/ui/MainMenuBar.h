#pragma once

#include "manager/ui/ManagerState.h"

namespace gs::manager {

// 顶部主菜单栏：文件（刷新/退出）、视图（切换四页签）、帮助（关于）。
class MainMenuBar {
public:
    static void Draw(UiState& ui, const ManagerActions& actions);
};

} // namespace gs::manager
