#pragma once

// Vulkan 着色器：SPIR-V 模块 + 管线布局。
//
// 布局（由 VKShaderKind 选择，公共 CreateShader 默认 Sprite，保持 M5/M6 行为不变）：
//   Sprite（2D）：set 0 纹理采样器 + push constant { mat4 u_ViewProjection }（64 字节，VERTEX）；
//   3D 各布局（Mesh / MeshInstanced / UI / ShadowDepth / ShadowDebug / Post）的 push constant
//   字段与字节数见下方 VKShaderKind 注释；光照 UBO（set 1）与阴影数组（set 2）由渲染器绑定。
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
    Mesh,            // 3D 逐物体：push constant 208 字节（M17.4）
                     // （VP 64 + Model 64 + Tint 16 + ReceiveLight 4 + AlphaCutoff 4 + Layered 4
                     //   + pad 4 + 选光 2×vec4 32 + LayerUvScale 16），顶点 + 片段阶段
    MeshInstanced,   // 3D 实例化（M11/M15.2）：push constant 96 字节
                     // （仅 VP 64 + 选光 2×vec4 32），顶点 + 片段阶段；
                     // model/tint 走实例属性（location 4..8）
    UI,              // 3D UI（E6.7）：push constant 160 字节（VP + Model + Tint + UvRect），
                     // 顶点 + 片段阶段；与 vk/ui.{vert,frag} 的 MeshPush 块一致
    ShadowDepth,     // 阴影深度预通道（M15.3）：无描述符集，push constant 128 字节
                     // （VP + Model），仅顶点阶段；与 vk/shadowdepth.vert 一致
    ShadowDebug,     // 阴影调试视图（M15.3）：set 0 普通采样器 + push constant 32 字节
                     // （u_Quad + u_Layer），顶点 + 片段阶段；与 vk/shadowdebug.* 一致
    Post,            // 后处理全屏 pass（M15.5）：set 0 = PostSetLayout（2 采样器）+
                     // push constant 80 字节（p0..p4，见 vk/post*.frag 的 PostPush 块），
                     // 顶点 + 片段阶段
};

// Mesh 布局的 push constant 大小，与 assets/shaders/vk/mesh.{vert,frag} 的 MeshPush 块一致。
// 注意标准保证最小 128B；本布局依赖设备 maxPushConstantsSize >= 208（本机 256），
// 小设备会在创建时直接报错（M15.2 预算记录见 log/光照渲染系统.md）。
inline constexpr u32 kMeshPushConstantBytes =
    static_cast<u32>(sizeof(glm::mat4) * 2 + sizeof(glm::vec4) * 5);
// UI 布局的 push constant 大小（在 Mesh 基础上追加 vec4 u_UvRect）。
inline constexpr u32 kUiPushConstantBytes =
    static_cast<u32>(sizeof(glm::mat4) * 2 + sizeof(glm::vec4) * 2);
// MeshInstanced 布局的 push constant 大小（修正后的 u_ViewProjection + 选光 2×vec4）。
inline constexpr u32 kMeshInstancedPushConstantBytes =
    static_cast<u32>(sizeof(glm::mat4) + sizeof(glm::vec4) * 2);
// 阴影深度通道 push constant 大小（u_ViewProjection + u_Model）。
inline constexpr u32 kShadowDepthPushConstantBytes = static_cast<u32>(sizeof(glm::mat4) * 2);
// 阴影调试视图 push constant 大小（vec4 u_Quad + float u_Layer + 12 字节对齐）。
inline constexpr u32 kShadowDebugPushConstantBytes =
    static_cast<u32>(sizeof(glm::vec4) + sizeof(glm::vec4));
// 后处理链 push constant 大小（5 × vec4：texelSize/阈值/knee/强度/曝光/边缘阈值/调色参数）。
inline constexpr u32 kPostPushConstantBytes = static_cast<u32>(sizeof(glm::vec4) * 5);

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
    // Vulkan：set 1 / binding 0 由 GLSL 与管线布局静态确定，这里无事可做。
    void SetUniformBlock(std::string_view blockName, u32 binding) override {
        GS_UNUSED(blockName);
        GS_UNUSED(binding);
    }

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
    float m_ReceiveLight = 1.0f;
    float m_AlphaCutoff = -1.0f;   // M15.4.2：< 0 = 关闭 alpha test
    float m_Layered = 0.0f;        // M17.4：> 0.5 时片元按权重混合 4 层
    glm::vec4 m_LayerUvScale{1.0f, 1.0f, 1.0f, 1.0f};
    glm::vec4 m_UvRect{0.0f, 0.0f, 1.0f, 1.0f};
    // 选光下标（M15.2）：sel0 = 下标[0..3]，sel1 = 下标[4..6] + 数量(.w)。
    glm::vec4 m_LightSel0{0.0f};
    glm::vec4 m_LightSel1{0.0f};
    // 阴影调试视图（M15.3）：NDC 矩形 + 数组层号。
    glm::vec4 m_Quad{0.0f, 0.0f, 1.0f, 1.0f};
    float m_Layer = 0.0f;
    // 后处理链（M15.5）：与 vk/post*.frag 的 PostPush 块逐项对应。
    //   p0: xy = texelSize, z = threshold, w = softKnee
    //   p1: x = intensity, y = exposure, z = 保留, w = edgeThreshold
    //   p2: xyz = lift, w = vignetteIntensity
    //   p3: xyz = gamma, w = vignetteSoftness
    //   p4: xyz = gain, w = 保留
    glm::vec4 m_PostP0{0.0f, 0.0f, 0.0f, 0.5f};
    glm::vec4 m_PostP1{0.0f, 1.0f, 0.0f, 0.125f};
    glm::vec4 m_PostP2{0.0f, 0.0f, 0.0f, 0.0f};
    glm::vec4 m_PostP3{1.0f, 1.0f, 1.0f, 0.5f};
    glm::vec4 m_PostP4{1.0f, 1.0f, 1.0f, 0.0f};
    std::string m_Name;
    std::unordered_set<std::string> m_Warned;
    bool m_Valid = false;
};

[[nodiscard]] std::unique_ptr<IShader> CreateShader(VKContext& context, const ShaderSource& source);

} // namespace vk
} // namespace gs
