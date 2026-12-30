#include "scripting/ScriptHostFactory.h"

#include "scripting/backend/dotnet/DotNetHost.h"

namespace gs {

std::unique_ptr<IScriptHost> CreateDefaultScriptHost() {
    return std::make_unique<DotNetHost>();
}

} // namespace gs
