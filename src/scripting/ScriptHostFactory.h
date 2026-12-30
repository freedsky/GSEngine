#pragma once

#include <memory>

#include "scripting/IScriptHost.h"

namespace gs {

// 创建默认脚本宿主（.NET 实现）。实现细节由 backend/dotnet 提供，
// 宿主层（编辑器/游戏 main）只经此工厂拿 IScriptHost，不接触运行时头。
[[nodiscard]] std::unique_ptr<IScriptHost> CreateDefaultScriptHost();

} // namespace gs
