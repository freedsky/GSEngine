#include "assets/ShaderLibrary.h"

#include <string>
#include <utility>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "platform/FileSystem.h"
#include "render/GraphicsBackend.h"

namespace gs {
namespace {

std::optional<ShaderSource> LoadOpenGLShader(std::string_view name, std::string_view fragName) {
    const std::string base = "shaders/gl/" + std::string(name);
    const std::string vertPath = base + ".vert";
    const std::string fragPath = "shaders/gl/" + std::string(fragName) + ".frag";

    auto vertex = FileSystem::ReadText(AssetPaths::PathOf(vertPath));
    if (!vertex) {
        GS_LOG_ERROR("ShaderLibrary: 读取 OpenGL 顶点着色器失败: {}", vertPath);
        return std::nullopt;
    }
    auto fragment = FileSystem::ReadText(AssetPaths::PathOf(fragPath));
    if (!fragment) {
        GS_LOG_ERROR("ShaderLibrary: 读取 OpenGL 片段着色器失败: {}", fragPath);
        return std::nullopt;
    }

    ShaderSource source;
    source.name = std::string(name);
    source.vertex = std::move(*vertex);
    source.fragment = std::move(*fragment);
    return source;
}

std::optional<ShaderSource> LoadVulkanShader(std::string_view name, std::string_view fragName) {
    const std::string base = "shaders/vk/" + std::string(name);
    const std::string fragBase = "shaders/vk/" + std::string(fragName);
    const std::string vertSpvPath = base + ".vert.spv";
    const std::string fragSpvPath = fragBase + ".frag.spv";

    // SPIR-V 是 Vulkan 运行时的硬需求：缺了直接明确报错（提示用 tools/compile_shaders.bat 生成）。
    auto vertexSpirv = FileSystem::ReadBinary(AssetPaths::PathOf(vertSpvPath));
    if (!vertexSpirv || vertexSpirv->empty()) {
        GS_LOG_ERROR("ShaderLibrary: 读取 Vulkan 顶点着色器失败: {}（用 tools\\compile_shaders.bat 生成）",
                     vertSpvPath);
        return std::nullopt;
    }
    auto fragmentSpirv = FileSystem::ReadBinary(AssetPaths::PathOf(fragSpvPath));
    if (!fragmentSpirv || fragmentSpirv->empty()) {
        GS_LOG_ERROR("ShaderLibrary: 读取 Vulkan 片段着色器失败: {}（用 tools\\compile_shaders.bat 生成）",
                     fragSpvPath);
        return std::nullopt;
    }

    ShaderSource source;
    source.name = std::string(name);

    // GLSL 源码对 Vulkan 运行时不是必需（Vulkan 只吃 SPIR-V），但有就读进来：
    // ShaderSource 同时带文本便于调试/日志，缺了不当作失败。
    if (auto vertexText = FileSystem::ReadText(AssetPaths::PathOf(base + ".vert"))) {
        source.vertex = std::move(*vertexText);
    }
    if (auto fragmentText = FileSystem::ReadText(AssetPaths::PathOf(fragBase + ".frag"))) {
        source.fragment = std::move(*fragmentText);
    }

    source.vertexSpirv = std::move(*vertexSpirv);
    source.fragmentSpirv = std::move(*fragmentSpirv);
    return source;
}

} // namespace

std::optional<ShaderSource> ShaderLibrary::LoadSpriteShader() {
    return LoadShader("sprite");
}

std::optional<ShaderSource> ShaderLibrary::LoadMeshShader() {
    return LoadShader("mesh");
}

std::optional<ShaderSource> ShaderLibrary::LoadMeshInstancedShader() {
    return LoadShader("mesh_instanced");
}

std::optional<ShaderSource> ShaderLibrary::LoadUIShader() {
    return LoadShader("ui");
}

std::optional<ShaderSource> ShaderLibrary::LoadShader(std::string_view name) {
    if (ActiveApi() == GraphicsApi::Vulkan) {
        return LoadVulkanShader(name, name);
    }
    return LoadOpenGLShader(name, name);
}

std::optional<ShaderSource> ShaderLibrary::LoadShaderPair(std::string_view vertName,
                                                          std::string_view fragName) {
    if (ActiveApi() == GraphicsApi::Vulkan) {
        return LoadVulkanShader(vertName, fragName);
    }
    return LoadOpenGLShader(vertName, fragName);
}

} // namespace gs
