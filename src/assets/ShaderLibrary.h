#pragma once

#include <optional>
#include <string_view>

#include "render/Shader.h"

namespace gs {

// 着色器资产的统一加载入口：按当前激活的图形后端选文件、填 ShaderSource。
//
//   OpenGL → assets/shaders/gl/<name>.vert + .frag（GLSL 330 源码）
//   Vulkan → assets/shaders/vk/<name>.vert.spv + <name>.frag.spv（SPIR-V，必需）
//            assets/shaders/vk/<name>.vert + .frag（GLSL 450 源码，仅作诊断，可缺）
//   Auto / 未激活后端 → 按 OpenGL 路径处理
//
// 失败时写明确日志（指出缺哪个文件）并返回 nullopt，不抛异常；
// 上层（Renderer2DFactory / ConsoleLayer）据此走既有的"渲染器创建失败"降级路径。
//
// 为什么放在 assets 层：读文件属于 assets/platform 的职责，render 层保持"不碰文件"。
class ShaderLibrary {
public:
    [[nodiscard]] static std::optional<ShaderSource> LoadSpriteShader();
    // 3D 网格着色器（shaders/<gl|vk>/mesh.{vert,frag} 及 vk 版 .spv）。
    [[nodiscard]] static std::optional<ShaderSource> LoadMeshShader();
    // 3D 实例化网格着色器（shaders/<gl|vk>/mesh_instanced.{vert,frag} 及 vk 版 .spv）。
    [[nodiscard]] static std::optional<ShaderSource> LoadMeshInstancedShader();
    // 3D UI 着色器（无光照、贴图×tint；shaders/<gl|vk>/ui.{vert,frag} 及 vk 版 .spv）。
    [[nodiscard]] static std::optional<ShaderSource> LoadUIShader();
    [[nodiscard]] static std::optional<ShaderSource> LoadShader(std::string_view name);
};

} // namespace gs
