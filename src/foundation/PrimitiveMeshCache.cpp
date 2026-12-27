#include "foundation/PrimitiveMeshCache.h"

#include <memory>

#include <glm/glm.hpp>

#include "core/Log.h"
#include "foundation/TerrainFixture.h"
#include "render/Mesh.h"

namespace gs {
namespace {

struct PrimitiveMeshCacheStorage {
    std::shared_ptr<Mesh> box;
    std::shared_ptr<Mesh> plane;
    std::shared_ptr<Mesh> terrain;
};

PrimitiveMeshCacheStorage& Storage() {
    // 函数内 static：避免跨 TU 静态初始化顺序问题；首次访问时图形后端已由 Application 激活。
    static PrimitiveMeshCacheStorage s_Storage;
    return s_Storage;
}

std::shared_ptr<Mesh> CreateUnitBox() {
    auto mesh = Mesh::Create(MakeBoxMeshData(glm::vec3{1.0f, 1.0f, 1.0f}));
    if (mesh == nullptr) {
        GS_LOG_WARN("PrimitiveMeshCache: 单位立方体网格创建失败（图形后端是否已就绪？）");
    }
    return mesh;
}

std::shared_ptr<Mesh> CreateUnitPlane() {
    auto mesh = Mesh::Create(MakePlaneMeshData(1.0f, 1.0f, 1));
    if (mesh == nullptr) {
        GS_LOG_WARN("PrimitiveMeshCache: 单位平面网格创建失败（图形后端是否已就绪？）");
    }
    return mesh;
}

std::shared_ptr<Mesh> CreateTerrain() {
    auto mesh = Mesh::Create(MakeTerrainMeshData());
    if (mesh == nullptr) {
        GS_LOG_WARN("PrimitiveMeshCache: 地形夹具网格创建失败（图形后端是否已就绪？）");
    }
    return mesh;
}

} // namespace

const Mesh* PrimitiveMeshCache::Box() {
    PrimitiveMeshCacheStorage& storage = Storage();
    if (storage.box == nullptr) {
        storage.box = CreateUnitBox();
    }
    return storage.box.get();
}

const Mesh* PrimitiveMeshCache::Plane() {
    PrimitiveMeshCacheStorage& storage = Storage();
    if (storage.plane == nullptr) {
        storage.plane = CreateUnitPlane();
    }
    return storage.plane.get();
}

const Mesh* PrimitiveMeshCache::Terrain() {
    PrimitiveMeshCacheStorage& storage = Storage();
    if (storage.terrain == nullptr) {
        storage.terrain = CreateTerrain();
    }
    return storage.terrain.get();
}

void PrimitiveMeshCache::Clear() {
    PrimitiveMeshCacheStorage& storage = Storage();
    storage.box.reset();
    storage.plane.reset();
    storage.terrain.reset();
}

} // namespace gs
