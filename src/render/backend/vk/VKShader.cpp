#include "render/backend/vk/VKShader.h"

#include <cstddef>

#include "core/Log.h"
#include "render/backend/vk/VKCommon.h"

#include <utility>

namespace gs {
namespace vk {
namespace {

// 与 assets/shaders/vk/mesh.{vert,frag} 的 push_constant 块逐项对应：
//   offset 0:   mat4 u_ViewProjection
//   offset 64:  mat4 u_Model
//   offset 128: vec4 u_Tint
//   offset 144: float u_ReceiveLight
//   offset 148: float u_AlphaCutoff
//   offset 152: float u_Layered
//   offset 156: float padding
//   offset 160: vec4 u_LightSel0（选光下标 0..3）
//   offset 176: vec4 u_LightSel1（选光下标 4..6 + .w 数量）
//   offset 192: vec4 u_LayerUvScale（M17.4 4 层 uvScale）
struct MeshPushConstants {
    glm::mat4 viewProjection;
    glm::mat4 model;
    glm::vec4 tint;
    float receiveLight;
    float alphaCutoff;
    float layered;
    float padding;
    glm::vec4 lightSel0;
    glm::vec4 lightSel1;
    glm::vec4 layerUvScale;
};

static_assert(sizeof(MeshPushConstants) == kMeshPushConstantBytes, "Mesh push constant 大小不符");
static_assert(offsetof(MeshPushConstants, viewProjection) == 0, "viewProjection 偏移应为 0");
static_assert(offsetof(MeshPushConstants, model) == 64, "model 偏移应为 64");
static_assert(offsetof(MeshPushConstants, tint) == 128, "tint 偏移应为 128");
static_assert(offsetof(MeshPushConstants, receiveLight) == 144, "receiveLight 偏移应为 144");
static_assert(offsetof(MeshPushConstants, alphaCutoff) == 148, "alphaCutoff 偏移应为 148");
static_assert(offsetof(MeshPushConstants, layered) == 152, "layered 偏移应为 152");
static_assert(offsetof(MeshPushConstants, lightSel0) == 160, "lightSel0 偏移应为 160");
static_assert(offsetof(MeshPushConstants, lightSel1) == 176, "lightSel1 偏移应为 176");
static_assert(offsetof(MeshPushConstants, layerUvScale) == 192, "layerUvScale 偏移应为 192");

// 与 assets/shaders/vk/mesh_instanced.{vert,frag} 的 push_constant 块逐项对应：
//   offset 0:   mat4 u_ViewProjection
//   offset 64:  vec4 u_LightSel0
//   offset 80:  vec4 u_LightSel1
struct InstancedPushConstants {
    glm::mat4 viewProjection;
    glm::vec4 lightSel0;
    glm::vec4 lightSel1;
};

static_assert(sizeof(InstancedPushConstants) == kMeshInstancedPushConstantBytes,
              "MeshInstanced push constant 大小不符");
static_assert(offsetof(InstancedPushConstants, viewProjection) == 0,
              "Instanced viewProjection 偏移应为 0");
static_assert(offsetof(InstancedPushConstants, lightSel0) == 64,
              "Instanced lightSel0 偏移应为 64");
static_assert(offsetof(InstancedPushConstants, lightSel1) == 80,
              "Instanced lightSel1 偏移应为 80");

// 与 assets/shaders/vk/ui.{vert,frag} 的 push_constant 块逐项对应：
//   offset 0:   mat4 u_ViewProjection
//   offset 64:  mat4 u_Model
//   offset 128: vec4 u_Tint
//   offset 144: vec4 u_UvRect
struct UiPushConstants {
    glm::mat4 viewProjection;
    glm::mat4 model;
    glm::vec4 tint;
    glm::vec4 uvRect;
};

static_assert(sizeof(UiPushConstants) == kUiPushConstantBytes, "UI push constant 大小不符");
static_assert(offsetof(UiPushConstants, viewProjection) == 0, "viewProjection 偏移应为 0");
static_assert(offsetof(UiPushConstants, model) == 64, "model 偏移应为 64");
static_assert(offsetof(UiPushConstants, tint) == 128, "tint 偏移应为 128");
static_assert(offsetof(UiPushConstants, uvRect) == 144, "uvRect 偏移应为 144");

// 与 assets/shaders/vk/shadowdepth.vert 的 push_constant 块逐项对应。
struct ShadowDepthPushConstants {
    glm::mat4 viewProjection;
    glm::mat4 model;
};
static_assert(sizeof(ShadowDepthPushConstants) == kShadowDepthPushConstantBytes,
              "ShadowDepth push constant 大小不符");

// 与 assets/shaders/vk/shadowdebug.{vert,frag} 的 push_constant 块逐项对应。
struct ShadowDebugPushConstants {
    glm::vec4 quad;
    float layer;
    float padding[3];
};
static_assert(sizeof(ShadowDebugPushConstants) == kShadowDebugPushConstantBytes,
              "ShadowDebug push constant 大小不符");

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

VKShader::VKShader(VKContext& context, const ShaderSource& source, VKShaderKind kind)
    : m_Context(&context), m_Kind(kind), m_Name(source.name) {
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
    if (m_Kind == VKShaderKind::Mesh &&
        context.DeviceProperties().limits.maxPushConstantsSize < kMeshPushConstantBytes) {
        GS_LOG_ERROR("Shader '{}': 设备 maxPushConstantsSize={} 小于 3D 所需的 {} 字节", m_Name,
                     context.DeviceProperties().limits.maxPushConstantsSize,
                     kMeshPushConstantBytes);
        return;
    }
    if (m_Kind == VKShaderKind::MeshInstanced &&
        context.DeviceProperties().limits.maxPushConstantsSize < kMeshInstancedPushConstantBytes) {
        GS_LOG_ERROR("Shader '{}': 设备 maxPushConstantsSize={} 小于 3D 实例化所需的 {} 字节",
                     m_Name, context.DeviceProperties().limits.maxPushConstantsSize,
                     kMeshInstancedPushConstantBytes);
        return;
    }
    if (m_Kind == VKShaderKind::UI &&
        context.DeviceProperties().limits.maxPushConstantsSize < kUiPushConstantBytes) {
        GS_LOG_ERROR("Shader '{}': 设备 maxPushConstantsSize={} 小于 3D UI 所需的 {} 字节", m_Name,
                     context.DeviceProperties().limits.maxPushConstantsSize,
                     kUiPushConstantBytes);
        return;
    }
    if (m_Kind == VKShaderKind::ShadowDepth &&
        context.DeviceProperties().limits.maxPushConstantsSize < kShadowDepthPushConstantBytes) {
        GS_LOG_ERROR("Shader '{}': 设备 maxPushConstantsSize={} 小于阴影深度通道所需的 {} 字节",
                     m_Name, context.DeviceProperties().limits.maxPushConstantsSize,
                     kShadowDepthPushConstantBytes);
        return;
    }
    if (m_Kind == VKShaderKind::Post &&
        context.DeviceProperties().limits.maxPushConstantsSize < kPostPushConstantBytes) {
        GS_LOG_ERROR("Shader '{}': 设备 maxPushConstantsSize={} 小于后处理链所需的 {} 字节", m_Name,
                     context.DeviceProperties().limits.maxPushConstantsSize,
                     kPostPushConstantBytes);
        return;
    }
    if (m_Kind == VKShaderKind::Post && context.PostSetLayout() == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Shader '{}': 后处理描述符集布局未就绪", m_Name);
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

    // 布局：
    //   set 0：纹理采样器（全部种类共用）；
    //   set 1：光照/材质 UBO（Mesh / MeshInstanced，M15.0 起）；
    //   set 2：阴影采样器（Mesh / MeshInstanced，M15.3 起：级联 + 聚光 compare 采样器）。
    //   ShadowDepth 无描述符集（纯 push constant）；ShadowDebug 只用 set 0。
    const VkDescriptorSetLayout setLayouts[3] = {
        m_Kind == VKShaderKind::Post ? context.PostSetLayout() : context.TextureSetLayout(),
        context.UniformSetLayout(), context.ShadowSetLayout()};
    VkPushConstantRange pushRange{};
    pushRange.offset = 0;
    if (m_Kind == VKShaderKind::Mesh) {
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushRange.size = kMeshPushConstantBytes;
    } else if (m_Kind == VKShaderKind::Post) {
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushRange.size = kPostPushConstantBytes;
    } else if (m_Kind == VKShaderKind::UI) {
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushRange.size = kUiPushConstantBytes;
    } else if (m_Kind == VKShaderKind::MeshInstanced) {
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushRange.size = kMeshInstancedPushConstantBytes;
    } else if (m_Kind == VKShaderKind::ShadowDepth) {
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        pushRange.size = kShadowDepthPushConstantBytes;
    } else if (m_Kind == VKShaderKind::ShadowDebug) {
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushRange.size = kShadowDebugPushConstantBytes;
    } else {
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        pushRange.size = static_cast<u32>(sizeof(glm::mat4));
    }

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    if (m_Kind == VKShaderKind::Mesh || m_Kind == VKShaderKind::MeshInstanced) {
        if (setLayouts[1] == VK_NULL_HANDLE || setLayouts[2] == VK_NULL_HANDLE) {
            GS_LOG_ERROR("Shader '{}': UBO/阴影描述符集布局未就绪", m_Name);
            vkDestroyShaderModule(device, m_VertexModule, nullptr);
            vkDestroyShaderModule(device, m_FragmentModule, nullptr);
            m_VertexModule = VK_NULL_HANDLE;
            m_FragmentModule = VK_NULL_HANDLE;
            return;
        }
        layoutInfo.setLayoutCount = 3;
    } else if (m_Kind == VKShaderKind::ShadowDepth) {
        layoutInfo.setLayoutCount = 0;
    } else {
        layoutInfo.setLayoutCount = 1;
    }
    layoutInfo.pSetLayouts = setLayouts;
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
    // 管线绑定发生在渲染器的绘制路径（管线依赖当前 render pass）。
}

void VKShader::Unbind() const {}

void VKShader::SetInt(std::string_view name, int value) {
    GS_UNUSED(value);
    // 纹理单元固定为 set 0/2 的对应 binding：GL 里 SetInt("u_Texture"/"u_ShadowCascade"/...) 在
    // 这里是合法的空操作。
    if (name == "u_Texture" || name == "u_Layer1" || name == "u_Layer2" ||
        name == "u_Layer3" || name == "u_ShadowCascade" || name == "u_ShadowSpot" ||
        name == "u_TexA" || name == "u_TexB") {
        return;
    }
    WarnUnsupported(name);
}

void VKShader::SetFloat(std::string_view name, float value) {
    if (m_Kind == VKShaderKind::Mesh && name == "u_ReceiveLight") {
        m_ReceiveLight = value;
        return;
    }
    if (m_Kind == VKShaderKind::Mesh && name == "u_AlphaCutoff") {
        m_AlphaCutoff = value;
        return;
    }
    if (m_Kind == VKShaderKind::Mesh && name == "u_Layered") {
        m_Layered = value;
        return;
    }
    if (m_Kind == VKShaderKind::ShadowDebug && name == "u_Layer") {
        m_Layer = value;
        return;
    }
    if (m_Kind == VKShaderKind::Post) {
        if (name == "u_Threshold") { m_PostP0.z = value; return; }
        if (name == "u_Knee") { m_PostP0.w = value; return; }
        if (name == "u_Intensity") { m_PostP1.x = value; return; }
        if (name == "u_Exposure") { m_PostP1.y = value; return; }
        if (name == "u_EdgeThreshold") { m_PostP1.w = value; return; }
        if (name == "u_VignetteIntensity") { m_PostP2.w = value; return; }
        if (name == "u_VignetteSoftness") { m_PostP3.w = value; return; }
    }
    GS_UNUSED(value);
    WarnUnsupported(name);
}

void VKShader::SetVec2(std::string_view name, const glm::vec2& value) {
    if (m_Kind == VKShaderKind::Post && name == "u_TexelSize") {
        m_PostP0.x = value.x;
        m_PostP0.y = value.y;
        return;
    }
    GS_UNUSED(value);
    WarnUnsupported(name);
}

void VKShader::SetVec3(std::string_view name, const glm::vec3& value) {
    if (m_Kind == VKShaderKind::Post) {
        if (name == "u_Lift") { m_PostP2.x = value.x; m_PostP2.y = value.y; m_PostP2.z = value.z; return; }
        if (name == "u_Gamma") { m_PostP3.x = value.x; m_PostP3.y = value.y; m_PostP3.z = value.z; return; }
        if (name == "u_Gain") { m_PostP4.x = value.x; m_PostP4.y = value.y; m_PostP4.z = value.z; return; }
    }
    GS_UNUSED(value);
    WarnUnsupported(name);
}

void VKShader::SetVec4(std::string_view name, const glm::vec4& value) {
    if ((m_Kind == VKShaderKind::Mesh || m_Kind == VKShaderKind::UI) && name == "u_Tint") {
        m_Tint = value;
        return;
    }
    if (m_Kind == VKShaderKind::UI && name == "u_UvRect") {
        m_UvRect = value;
        return;
    }
    if ((m_Kind == VKShaderKind::Mesh || m_Kind == VKShaderKind::MeshInstanced) &&
        name == "u_LightSel0") {
        m_LightSel0 = value;
        return;
    }
    if ((m_Kind == VKShaderKind::Mesh || m_Kind == VKShaderKind::MeshInstanced) &&
        name == "u_LightSel1") {
        m_LightSel1 = value;
        return;
    }
    if (m_Kind == VKShaderKind::Mesh && name == "u_LayerUvScale") {
        m_LayerUvScale = value;
        return;
    }
    if (m_Kind == VKShaderKind::ShadowDebug && name == "u_Quad") {
        m_Quad = value;
        return;
    }
    if (m_Kind == VKShaderKind::Post) {
        if (name == "u_Lift") { m_PostP2.x = value.x; m_PostP2.y = value.y; m_PostP2.z = value.z; return; }
        if (name == "u_Gamma") { m_PostP3.x = value.x; m_PostP3.y = value.y; m_PostP3.z = value.z; return; }
        if (name == "u_Gain") { m_PostP4.x = value.x; m_PostP4.y = value.y; m_PostP4.z = value.z; return; }
    }
    WarnUnsupported(name);
}

void VKShader::SetMat4(std::string_view name, const glm::mat4& value) {
    if (name == "u_ViewProjection") {
        m_ViewProjection = value;
        return;
    }
    if ((m_Kind == VKShaderKind::Mesh || m_Kind == VKShaderKind::UI ||
         m_Kind == VKShaderKind::ShadowDepth) &&
        name == "u_Model") {
        m_Model = value;
        return;
    }
    WarnUnsupported(name);
}

void VKShader::PushConstants(VkCommandBuffer cmd) const {
    if (!m_Valid || cmd == VK_NULL_HANDLE || m_PipelineLayout == VK_NULL_HANDLE) {
        return;
    }
    if (m_Kind == VKShaderKind::Mesh) {
        const MeshPushConstants data{m_ViewProjection, m_Model, m_Tint, m_ReceiveLight,
                                     m_AlphaCutoff, m_Layered, 0.0f, m_LightSel0, m_LightSel1,
                                     m_LayerUvScale};
        vkCmdPushConstants(cmd, m_PipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           kMeshPushConstantBytes, &data);
        return;
    }
    if (m_Kind == VKShaderKind::MeshInstanced) {
        const InstancedPushConstants data{m_ViewProjection, m_LightSel0, m_LightSel1};
        vkCmdPushConstants(cmd, m_PipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           kMeshInstancedPushConstantBytes, &data);
        return;
    }
    if (m_Kind == VKShaderKind::UI) {
        const UiPushConstants data{m_ViewProjection, m_Model, m_Tint, m_UvRect};
        vkCmdPushConstants(cmd, m_PipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           kUiPushConstantBytes, &data);
        return;
    }
    if (m_Kind == VKShaderKind::ShadowDepth) {
        const ShadowDepthPushConstants data{m_ViewProjection, m_Model};
        vkCmdPushConstants(cmd, m_PipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                           kShadowDepthPushConstantBytes, &data);
        return;
    }
    if (m_Kind == VKShaderKind::ShadowDebug) {
        const ShadowDebugPushConstants data{m_Quad, m_Layer, {0.0f, 0.0f, 0.0f}};
        vkCmdPushConstants(cmd, m_PipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           kShadowDebugPushConstantBytes, &data);
        return;
    }
    if (m_Kind == VKShaderKind::Post) {
        const glm::vec4 data[5] = {m_PostP0, m_PostP1, m_PostP2, m_PostP3, m_PostP4};
        vkCmdPushConstants(cmd, m_PipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           kPostPushConstantBytes, data);
        return;
    }
    // Sprite：只写 u_ViewProjection（64 字节，顶点阶段）。
    vkCmdPushConstants(cmd, m_PipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       static_cast<u32>(sizeof(glm::mat4)), &m_ViewProjection);
}

void VKShader::WarnUnsupported(std::string_view name) {
    const std::string key{name};
    if (!m_Warned.insert(key).second) {
        return;   // 同一名字只告警一次，避免高频调用刷屏
    }
    if (m_Kind == VKShaderKind::Mesh) {
        GS_LOG_WARN(
            "Shader '{}' 的 uniform '{}' 在 Vulkan Mesh 布局暂不支持（支持 push constant "
            "u_ViewProjection / u_Model / u_Tint / u_Layered / u_LayerUvScale 与固定纹理绑定 "
            "u_Texture / u_Layer1..3）",
            m_Name, key);
        return;
    }
    if (m_Kind == VKShaderKind::UI) {
        GS_LOG_WARN(
            "Shader '{}' 的 uniform '{}' 在 Vulkan UI 布局暂不支持（支持 push constant "
            "u_ViewProjection / u_Model / u_Tint / u_UvRect 与固定纹理绑定 u_Texture）",
            m_Name, key);
        return;
    }
    if (m_Kind == VKShaderKind::MeshInstanced) {
        GS_LOG_WARN(
            "Shader '{}' 的 uniform '{}' 在 Vulkan MeshInstanced 布局暂不支持（只支持 push "
            "constant u_ViewProjection / u_LightSel0 / u_LightSel1、固定纹理绑定 u_Texture；"
            "model/tint 走实例属性）",
            m_Name, key);
        return;
    }
    if (m_Kind == VKShaderKind::Post) {
        GS_LOG_WARN(
            "Shader '{}' 的 uniform '{}' 在 Vulkan Post 布局暂不支持（支持 push constant "
            "u_TexelSize / u_Threshold / u_Knee / u_Intensity / u_Exposure / u_EdgeThreshold / "
            "u_Lift / u_Gamma / u_Gain / u_VignetteIntensity / u_VignetteSoftness 与双采样器 "
            "u_TexA / u_TexB）",
            m_Name, key);
        return;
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
