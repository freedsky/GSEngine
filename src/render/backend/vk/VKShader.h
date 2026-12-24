#pragma once

// Vulkan 着色器：SPIR-V 模块 + 管线布局。
//
// 两种布局（由 VKShaderKind 选择，公共 CreateShader 默认 Sprite，保持 M5/M6 行为不变）：
//   Sprite（2D）：set 0 纹理采样器 + push constant { mat4 u_ViewProjection }（64 字节，VERTEX）；
//   Mesh  （3D）：set 0 纹理采样器 + push constant { mat4 u_ViewProjection; mat4 u_Model;
//                vec4 u_Tint; }（144 字节，VERTEX | FRAGMENT）。
// 不要改 Sprite 布局：sprite.vert 的 push_constant 与预编译 .spv 与它一一对应。
//
// 不持有 VkPipeline：管线依赖 render pass（离屏 R8G8B8A8 / 交换链 B8G8R8A8 / 带深度的离屏），
// 由 VKRenderer2D / VKRenderer3D 按"当前 pass + 格式"创建并缓存，这里只提供模块与布局。
//
// 只属于 render/backend/vk/；上层通过 IShader 使用。

#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>

#include <glm/glm.hpp>

#include "render/Shader.h"
#include "render/backend/vk/VKCommon.h"

namespace gs {
namespace vk {

class VKContext;

// 着色器布局种类：由内部渲染器在构造 VKShader 时选择，公共 IShader 工厂不暴露。
enum class VKShaderKind : u8 {
    Sprite,          // 2D：push constant 64 字节，仅顶点阶段
    Mesh,            // 3D 逐物体：push constant 144 字节（VP + Model + Tint），顶点 + 片段阶段
    MeshInstanced,   // 3D 实例化（M11）：push constant 64 字节（仅 VP），顶点阶段；
                     // model/tint 走实例属性（location 3..7）
    UI,              // 3D UI（E6.7）：push constant 160 字节（VP + Model + Tint + UvRect），
                     // 顶点 + 片段阶段；与 vk/ui.{vert,frag} 的 MeshPush 块一致
};

// Mesh 布局的 push constant 大小，与 assets/shaders/vk/mesh.{vert,frag} 的 MeshPush 块一致。
inline constexpr u32 kMeshPushConstantBytes =
    static_cast<u32>(sizeof(glm::mat4) * 2 + sizeof(glm::vec4));
// UI 布局的 push constant 大小（在 Mesh 基础上追加 vec4 u_UvRect）。
inline constexpr u32 kUiPushConstantBytes =
    static_cast<u32>(sizeof(glm::mat4) * 2 + sizeof(glm::vec4) * 2);
// MeshInstanced 布局的 push constant 大小（仅修正后的 u_ViewProjection）。
inline constexpr u32 kMeshInstancedPushConstantBytes = static_cast<u32>(sizeof(glm::mat4));

class VKShader final : public IShader {
public:
    VKShader(VKContext& context, const ShaderSource& source,
             VKShaderKind kind = VKShaderKind::Sprite);
    ~VKShader() override;

    VKShader(const VKShader&) = delete;
    VKShader& operator=(const VKShader&) = delete;

    // 管线与描述符集由渲染器在绘制时绑定；Bind/Unbind 不改命令缓冲状态。
    void Bind() const override;
    void Unbind() const override;

    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

    void SetInt(std::string_view name, int value) override;
    void SetFloat(std::string_view name, float value) override;
    void SetVec2(std::string_view name, const glm::vec2& value) override;
    void SetVec3(std::string_view name, const glm::vec3& value) override;
    void SetVec4(std::string_view name, const glm::vec4& value) override;
    void SetMat4(std::string_view name, const glm::mat4& value) override;

    // ---- 渲染器内部接口 ----
    [[nodiscard]] VkShaderModule VertexModule() const noexcept { return m_VertexModule; }
    [[nodiscard]] VkShaderModule FragmentModule() const noexcept { return m_FragmentModule; }
    [[nodiscard]] VkPipelineLayout PipelineLayout() const noexcept { return m_PipelineLayout; }
    [[nodiscard]] VKShaderKind Kind() const noexcept { return m_Kind; }
    // 把暂存的 uniform 写入 push constant（调用前必须已绑定使用同一布局的管线）。
    void PushConstants(VkCommandBuffer cmd) const;

private:
    void WarnUnsupported(std::string_view name);

    VKContext* m_Context = nullptr;
    VkShaderModule m_VertexModule = VK_NULL_HANDLE;
    VkShaderModule m_FragmentModule = VK_NULL_HANDLE;
    VkPipelineLayout m_PipelineLayout = VK_NULL_HANDLE;

    VKShaderKind m_Kind = VKShaderKind::Sprite;
    // 进 GPU 的 uniform（push constant）：
    //   Sprite 只用 m_ViewProjection；
    //   Mesh 用 m_ViewProjection（已左乘 VK 修正）、m_Model、m_Tint；
    //   UI 在 Mesh 基础上多一个 m_UvRect（逐字形子 UV）。
    glm::mat4 m_ViewProjection{1.0f};
    glm::mat4 m_Model{1.0f};
    glm::vec4 m_Tint{1.0f, 1.0f, 1.0f, 1.0f};
    glm::vec4 m_UvRect{0.0f, 0.0f, 1.0f, 1.0f};
    std::string m_Name;
    std::unordered_set<std::string> m_Warned;
    bool m_Valid = false;
};

[[nodiscard]] std::unique_ptr<IShader> CreateShader(VKContext& context, const ShaderSource& source);

} // namespace vk
} // namespace gs
