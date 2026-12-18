#include "render/backend/vk/VKShader.h"

#include "core/Log.h"
#include "render/backend/vk/VKCommon.h"

#include <utility>

namespace gs {
namespace vk {
namespace {

[[nodiscard]] VkShaderModule CreateModule(VkDevice device, const std::vector<u8>& code,
                                          const char* stageName, const std::string& shaderName) {
    if (code.empty()) {
        GS_LOG_ERROR("Shader '{}': {} SPIR-V 为空（用 tools\\compile_shaders.bat 生成 .spv）",
                     shaderName, stageName);
        return VK_NULL_HANDLE;
    }
    if (code.size() % 4 != 0) {
        GS_LOG_ERROR("Shader '{}': {} SPIR-V 大小 {} 不是 4 字节倍数", shaderName, stageName,
                     code.size());
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    createInfo.codeSize = code.size();
    createInfo.pCode = reinterpret_cast<const u32*>(code.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (!GS_VK_CHECK(vkCreateShaderModule(device, &createInfo, nullptr, &module),
                     "vkCreateShaderModule")) {
        return VK_NULL_HANDLE;
    }
    return module;
}

} // namespace

VKShader::VKShader(VKContext& context, const ShaderSource& source)
    : m_Context(&context), m_Name(source.name) {
    if (!context.IsValid() || context.Device() == VK_NULL_HANDLE ||
        context.TextureSetLayout() == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Shader '{}': Vulkan 上下文未就绪", m_Name);
        return;
    }
    if (source.vertexSpirv.empty() || source.fragmentSpirv.empty()) {
        GS_LOG_ERROR(
            "Shader '{}': Vulkan 后端需要 SPIR-V（顶点/片段模块为空；用 tools\\compile_shaders.bat "
            "生成 assets/shaders/vk/*.spv）",
            m_Name);
        return;
    }

    const VkDevice device = context.Device();
    m_VertexModule = CreateModule(device, source.vertexSpirv, "顶点", m_Name);
    if (m_VertexModule == VK_NULL_HANDLE) {
        return;
    }
    m_FragmentModule = CreateModule(device, source.fragmentSpirv, "片段", m_Name);
    if (m_FragmentModule == VK_NULL_HANDLE) {
        vkDestroyShaderModule(device, m_VertexModule, nullptr);
        m_VertexModule = VK_NULL_HANDLE;
        return;
    }

    // 与 sprite.frag / sprite.vert 的布局一一对应：
    //   set 0 / binding 0: COMBINED_IMAGE_SAMPLER（片段阶段）
    //   push constant: mat4 u_ViewProjection（顶点阶段，offset 0，64 字节）
    const VkDescriptorSetLayout setLayout = context.TextureSetLayout();
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pushRange.offset = 0;
    pushRange.size = static_cast<u32>(sizeof(glm::mat4));

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (!GS_VK_CHECK(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &m_PipelineLayout),
                     "vkCreatePipelineLayout(Shader)")) {
        m_PipelineLayout = VK_NULL_HANDLE;
        vkDestroyShaderModule(device, m_VertexModule, nullptr);
        vkDestroyShaderModule(device, m_FragmentModule, nullptr);
        m_VertexModule = VK_NULL_HANDLE;
        m_FragmentModule = VK_NULL_HANDLE;
        return;
    }

    m_Valid = true;
}

VKShader::~VKShader() {
    if (m_Context == nullptr) {
        return;
    }
    const VkDevice device = m_Context->Device();
    if (device == VK_NULL_HANDLE) {
        // 设备已销毁：模块与布局随之失效，无需（也不能）再销毁。
        m_Context = nullptr;
        return;
    }
    const VkPipelineLayout layout = m_PipelineLayout;
    const VkShaderModule vertex = m_VertexModule;
    const VkShaderModule fragment = m_FragmentModule;
    m_PipelineLayout = VK_NULL_HANDLE;
    m_VertexModule = VK_NULL_HANDLE;
    m_FragmentModule = VK_NULL_HANDLE;
    m_Context->DeferDestroy([device, layout, vertex, fragment]() {
        if (layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device, layout, nullptr);
        }
        if (vertex != VK_NULL_HANDLE) {
            vkDestroyShaderModule(device, vertex, nullptr);
        }
        if (fragment != VK_NULL_HANDLE) {
            vkDestroyShaderModule(device, fragment, nullptr);
        }
    });
    m_Context = nullptr;
}

void VKShader::Bind() const {
    // 管线绑定发生在 VKRenderer2D::DrawCommands（管线依赖当前 render pass）。
}

void VKShader::Unbind() const {}

void VKShader::SetInt(std::string_view name, int value) {
    GS_UNUSED(value);
    // 纹理单元固定为 set 0 / binding 0：GL 里那句 SetInt("u_Texture", 0) 在这里是合法的空操作。
    if (name == "u_Texture") {
        return;
    }
    WarnUnsupported(name);
}

void VKShader::SetFloat(std::string_view name, float value) {
    GS_UNUSED(value);
    WarnUnsupported(name);
}

void VKShader::SetVec2(std::string_view name, const glm::vec2& value) {
    GS_UNUSED(value);
    WarnUnsupported(name);
}

void VKShader::SetVec3(std::string_view name, const glm::vec3& value) {
    GS_UNUSED(value);
    WarnUnsupported(name);
}

void VKShader::SetVec4(std::string_view name, const glm::vec4& value) {
    GS_UNUSED(value);
    WarnUnsupported(name);
}

void VKShader::SetMat4(std::string_view name, const glm::mat4& value) {
    if (name == "u_ViewProjection") {
        m_ViewProjection = value;
        return;
    }
    WarnUnsupported(name);
}

void VKShader::PushConstants(VkCommandBuffer cmd) const {
    if (!m_Valid || cmd == VK_NULL_HANDLE || m_PipelineLayout == VK_NULL_HANDLE) {
        return;
    }
    vkCmdPushConstants(cmd, m_PipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       static_cast<u32>(sizeof(glm::mat4)), &m_ViewProjection);
}

void VKShader::WarnUnsupported(std::string_view name) {
    const std::string key{name};
    if (!m_Warned.insert(key).second) {
        return;   // 同一名字只告警一次，避免高频调用刷屏
    }
    GS_LOG_WARN(
        "Shader '{}' 的 uniform '{}' 在 Vulkan 后端暂不支持（当前只实现 push constant "
        "u_ViewProjection 与固定纹理绑定 u_Texture）",
        m_Name, key);
}

std::unique_ptr<IShader> CreateShader(VKContext& context, const ShaderSource& source) {
    auto shader = std::make_unique<VKShader>(context, source);
    if (!shader->IsValid()) {
        return nullptr;
    }
    return shader;
}

} // namespace vk
} // namespace gs
