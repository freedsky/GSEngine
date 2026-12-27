#pragma once

#include <cstddef>
#include <string_view>

#include "foundation/AssetRegistry.h"

namespace gs {

class ResourceManager;
class Model;
class Mesh;

// ---- AssetServices（T2-B B6 实例入口）--------------------------------------
// 把"模型/图元缓存"和"资产账本"收拢到一个**实例**里，由 Application 持有并经
// EngineContext 暴露给各层使用——为将来真正的多实例/并行加载铺路。
// 现有 ModelCache/PrimitiveMeshCache 的静态 API 保持兼容（其余旧调用点不受影响），
// 本类是**实例入口**：新代码应优先通过 EngineContext::assets 使用。
//
// 生命周期：由 Application 持有；Clear() 负责按"ModelCache → PrimitiveMeshCache →
// (随后) ResourceManager"的顺序释放 GPU 模型/网格（顺序是硬约束）。
class AssetServices {
public:
    explicit AssetServices(ResourceManager& resources);
    ~AssetServices();

    AssetServices(const AssetServices&) = delete;
    AssetServices& operator=(const AssetServices&) = delete;

    [[nodiscard]] const Model* LoadModel(std::string_view path);
    [[nodiscard]] const Mesh* PrimitiveBox();
    [[nodiscard]] const Mesh* PrimitivePlane();
    [[nodiscard]] const Mesh* PrimitiveTerrain(); // M15.6 地形夹具网格（TerrainFixture）

    [[nodiscard]] AssetRegistry& Registry() noexcept { return m_Registry; }
    [[nodiscard]] const AssetRegistry& Registry() const noexcept { return m_Registry; }

    // 回收 refCount==0 且 Ready 的资产并真实卸载其纹理；返回回收数量。
    std::size_t CollectGarbage();

    // 释放本实例管理的 GPU 模型/图元网格（必须在 ResourceManager::Clear 之前调用）。
    void Clear();

private:
    ResourceManager& m_Resources;
    AssetRegistry m_Registry;
};

} // namespace gs
