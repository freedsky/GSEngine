#pragma once

#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs {

class Mesh;
class ITexture;

// 模型的一个可绘制部件：GPU 网格 + 材质槽 + 模型内局部变换。
// mesh 由 Model 持有；上层（framework::MeshRenderer / Scene 收集）只借用裸指针。
struct ModelPart {
    std::shared_ptr<Mesh> mesh;
    u32 materialIndex = 0;
    glm::mat4 localTransform{1.0f};
};

// 模型材质槽：贴图借用 ResourceManager 的稳定指针；tint 来自导入时的基础色。
struct ModelMaterialSlot {
    const ITexture* texture = nullptr;
    glm::vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    std::string name;
};

// GPU 侧模型：一组 Mesh + 材质槽 + 模型空间 AABB。
//
// 与 Mesh / PrimitiveMeshCache 的分工：
//   - 导入解析与材质贴图解析在 assets / foundation::ModelCache；这里只做 GPU 资源聚合；
//   - 本类不认识文件、不认识 importer，也不认识 GL/Vulkan（Mesh 已封装）；
//   - 析构时按 ModelPart 逆序释放 Mesh（Mesh 析构释放 VAO/VBO/IBO）；
//     必须在图形后端仍存活时销毁——由 ModelCache::Clear（Application 关机时）保证。
class Model {
public:
    Model() = default;
    ~Model();

    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;

    // 组合创建（由 foundation::ModelCache 在把 ModelData 转成 GPU 资源后调用）。
    // parts 为空返回 nullptr；每个 part 的空 mesh 会被跳过。
    [[nodiscard]] static std::shared_ptr<Model> Create(std::vector<ModelPart> parts,
                                                       std::vector<ModelMaterialSlot> materials,
                                                       const glm::vec3& boundsMin,
                                                       const glm::vec3& boundsMax);

    [[nodiscard]] const std::vector<ModelPart>& Parts() const noexcept { return m_Parts; }
    [[nodiscard]] const std::vector<ModelMaterialSlot>& Materials() const noexcept {
        return m_Materials;
    }
    [[nodiscard]] const glm::vec3& BoundsMin() const noexcept { return m_BoundsMin; }
    [[nodiscard]] const glm::vec3& BoundsMax() const noexcept { return m_BoundsMax; }
    [[nodiscard]] bool IsValid() const noexcept { return !m_Parts.empty(); }

private:
    std::vector<ModelPart> m_Parts;
    std::vector<ModelMaterialSlot> m_Materials;
    glm::vec3 m_BoundsMin{0.0f};
    glm::vec3 m_BoundsMax{0.0f};
};

} // namespace gs
