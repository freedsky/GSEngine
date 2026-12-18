#pragma once

// Vulkan 着色器：SPIR-V 模块 + 管线布局（set 0 纹理采样器 + push constant u_ViewProjection）。
//
// 不持有 VkPipeline：管线依赖 render pass（离屏 R8G8B8A8 / 交换链 B8G8R8A8），
// 由 VKRenderer2D 按"当前 pass + 格式"创建并缓存，这里只提供模块与布局。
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

class VKShader final : public IShader {
public:
    VKShader(VKContext& context, const ShaderSource& source);
    ~VKShader() override;

    VKShader(const VKShader&) = delete;
    VKShader& operator=(const VKShader&) = delete;

    // 管线与描述符集由 VKRenderer2D 在绘制时绑定；Bind/Unbind 不改命令缓冲状态。
    void Bind() const override;
    void Unbind() const override;

    [[nodiscard]] bool IsValid() const noexcept override { return m_Valid; }

    void SetInt(std::string_view name, int value) override;
    void SetFloat(std::string_view name, float value) override;
    void SetVec2(std::string_view name, const glm::vec2& value) override;
    void SetVec3(std::string_view name, const glm::vec3& value) override;
    void SetVec4(std::string_view name, const glm::vec4& value) override;
    void SetMat4(std::string_view name, const glm::mat4& value) override;

    // ---- VKRenderer2D 内部接口 ----
    [[nodiscard]] VkShaderModule VertexModule() const noexcept { return m_VertexModule; }
    [[nodiscard]] VkShaderModule FragmentModule() const noexcept { return m_FragmentModule; }
    [[nodiscard]] VkPipelineLayout PipelineLayout() const noexcept { return m_PipelineLayout; }
    // 把暂存的 u_ViewProjection 写入 push constant（调用前必须已绑定使用同一布局的管线）。
    void PushConstants(VkCommandBuffer cmd) const;

private:
    void WarnUnsupported(std::string_view name);

    VKContext* m_Context = nullptr;
    VkShaderModule m_VertexModule = VK_NULL_HANDLE;
    VkShaderModule m_FragmentModule = VK_NULL_HANDLE;
    VkPipelineLayout m_PipelineLayout = VK_NULL_HANDLE;

    // 唯一真正进 GPU 的 uniform：顶点投影矩阵（64 字节 push constant）。
    glm::mat4 m_ViewProjection{1.0f};
    std::string m_Name;
    std::unordered_set<std::string> m_Warned;
    bool m_Valid = false;
};

[[nodiscard]] std::unique_ptr<IShader> CreateShader(VKContext& context, const ShaderSource& source);

} // namespace vk
} // namespace gs
