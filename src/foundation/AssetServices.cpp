#include "foundation/AssetServices.h"

#include <string>
#include <vector>

#include "core/Log.h"
#include "foundation/ModelCache.h"
#include "foundation/PrimitiveMeshCache.h"
#include "foundation/ResourceManager.h"

namespace gs {

AssetServices::AssetServices(ResourceManager& resources) : m_Resources(resources) {}

AssetServices::~AssetServices() = default;

const Model* AssetServices::LoadModel(std::string_view path) {
    return ModelCache::Load(path, m_Resources);
}

const Mesh* AssetServices::PrimitiveBox() {
    return PrimitiveMeshCache::Box();
}

const Mesh* AssetServices::PrimitivePlane() {
    return PrimitiveMeshCache::Plane();
}

const Mesh* AssetServices::PrimitiveTerrain() {
    return PrimitiveMeshCache::Terrain();
}

std::size_t AssetServices::CollectGarbage() {
    const std::vector<AssetKey> removed = m_Registry.UnloadUnused();
    std::size_t freed = 0;
    for (const AssetKey& key : removed) {
        if (m_Resources.UnloadTexture(key)) {
            ++freed;
        }
    }
    if (!removed.empty()) {
        GS_LOG_INFO("AssetServices: 回收 {} 个资产（卸载纹理 {} 个）", removed.size(), freed);
    }
    return removed.size();
}

void AssetServices::Clear() {
    // 顺序硬约束：模型缓存先于 ResourceManager（材质贴图是借用指针）。
    ModelCache::Clear();
    PrimitiveMeshCache::Clear();
}

} // namespace gs
