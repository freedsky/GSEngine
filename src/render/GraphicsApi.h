#pragma once

#include <string_view>

#include "core/Types.h"

namespace gs {

// 图形后端标识。
//
// Auto 不是某个具体后端，而是"启动期自动选择"：
//   候选顺序是 Vulkan → OpenGL，前者初始化失败自动回退后者（见 Application::Initialize）。
// 枚举值同时用作后端注册表下标（见 render/backend/BackendRegistry.cpp），新增后端请同步。
enum class GraphicsApi : u8 {
    Auto = 0,
    OpenGL = 1,
    Vulkan = 2,
    // 预留：DirectX12 —— 届时在 backend/ 下新增 d3d12/ 目录并在注册表加一项即可
};

[[nodiscard]] constexpr const char* ToString(GraphicsApi api) noexcept {
    switch (api) {
        case GraphicsApi::Auto:   return "Auto";
        case GraphicsApi::OpenGL: return "OpenGL";
        case GraphicsApi::Vulkan: return "Vulkan";
    }
    return "Unknown";
}

// 命令行/配置里的后端名解析，大小写不敏感：
//   auto | opengl | gl | vulkan | vk
// 无法识别时返回 false，且不改动 out。
[[nodiscard]] inline bool ParseGraphicsApi(std::string_view text, GraphicsApi& out) noexcept {
    auto equalsIgnoreCase = [](std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            char ca = a[i];
            char cb = b[i];
            if (ca >= 'A' && ca <= 'Z') {
                ca = static_cast<char>(ca - 'A' + 'a');
            }
            if (ca != cb) {
                return false;
            }
        }
        return true;
    };

    if (equalsIgnoreCase(text, "auto")) {
        out = GraphicsApi::Auto;
        return true;
    }
    if (equalsIgnoreCase(text, "opengl") || equalsIgnoreCase(text, "gl")) {
        out = GraphicsApi::OpenGL;
        return true;
    }
    if (equalsIgnoreCase(text, "vulkan") || equalsIgnoreCase(text, "vk")) {
        out = GraphicsApi::Vulkan;
        return true;
    }
    return false;
}

} // namespace gs
