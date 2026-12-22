#include "render/Model.h"

#include <utility>

#include "render/Mesh.h"

namespace gs {

Model::~Model() {
    // 先叶子（Mesh 的 GPU 资源）再容器；清空顺序与 Mesh 内部析构一致。
    m_Parts.clear();
    m_Materials.clear();
}

std::shared_ptr<Model> Model::Create(std::vector<ModelPart> parts,
                                     std::vector<ModelMaterialSlot> materials,
                                     const glm::vec3& boundsMin, const glm::vec3& boundsMax) {
    std::vector<ModelPart> validParts;
    validParts.reserve(parts.size());
    for (ModelPart& part : parts) {
        if (part.mesh != nullptr && part.mesh->IsValid()) {
            validParts.push_back(std::move(part));
        }
    }
    if (validParts.empty()) {
        return nullptr;
    }
    auto model = std::make_shared<Model>();
    model->m_Parts = std::move(validParts);
    model->m_Materials = std::move(materials);
    model->m_BoundsMin = boundsMin;
    model->m_BoundsMax = boundsMax;
    return model;
}

} // namespace gs
