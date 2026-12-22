#include "foundation/ModelCache.h"

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "assets/ModelData.h"
#include "assets/loaders/ModelLoader.h"
#include "core/Log.h"
#include "foundation/ResourceManager.h"
#include "render/Mesh.h"
#include "render/Model.h"

namespace gs {
namespace {

struct ModelCacheStorage {
    // 字符串键 → shared_ptr<Model>：emplace 只移动 shared_ptr，Model 对象地址稳定。
    std::unordered_map<std::string, std::shared_ptr<Model>> models;
    std::unordered_set<std::string> loggedFailures;   // 失败日志去重（失败不缓存）
};

ModelCacheStorage& Storage() {
    static ModelCacheStorage s_Storage;
    return s_Storage;
}

std::string EmbeddedTextureKey(std::string_view modelKey, std::size_t materialIndex) {
    std::string key = "embedded://";
    key += modelKey;
    key += '#';
    key += std::to_string(materialIndex);
    return key;
}

} // namespace

const Model* ModelCache::Load(std::string_view path, ResourceManager& resources) {
    RegisterBuiltinModelLoaders();
    const std::string key = model_util::NormalizePath(path);
    if (key.empty()) {
        GS_LOG_WARN("ModelCache: 模型路径为空");
        return nullptr;
    }
    ModelCacheStorage& storage = Storage();
    if (const auto it = storage.models.find(key); it != storage.models.end()) {
        return it->second.get();
    }

    const auto logFailure = [&storage, &key](const char* message, const char* detail) {
        if (storage.loggedFailures.emplace(key).second) {
            GS_LOG_ERROR("ModelCache: {}: '{}'{}", message, key, detail);
        }
    };

    auto data = LoadModelFile(key);
    if (!data || !data->IsValid()) {
        logFailure("模型加载失败", "（原因见上方导入器日志）");
        return nullptr;
    }

    // 材质槽 → 贴图指针（外部路径或内嵌图像，均走 ResourceManager 缓存）。
    std::vector<ModelMaterialSlot> materialSlots;
    materialSlots.reserve(data->materials.size());
    for (std::size_t i = 0; i < data->materials.size(); ++i) {
        const ModelMaterial& source = data->materials[i];
        ModelMaterialSlot slot;
        slot.name = source.name;
        slot.tint = source.tint;
        if (!source.embeddedTexture.Empty()) {
            slot.texture = resources.LoadTextureFromImage(EmbeddedTextureKey(key, i),
                                                          source.embeddedTexture);
        } else if (!source.texturePath.empty()) {
            slot.texture = resources.LoadTexture(source.texturePath);
            if (slot.texture == nullptr) {
                GS_LOG_WARN("ModelCache: '{}' 材质 '{}' 的贴图 '{}' 加载失败，按纯色显示", key,
                            source.name, source.texturePath);
            }
        }
        materialSlots.push_back(std::move(slot));
    }
    if (materialSlots.empty()) {
        ModelMaterialSlot fallback;
        fallback.name = "default";
        materialSlots.push_back(std::move(fallback));
    }

    // CPU 网格 → GPU Mesh；任一子网格失败则整体失败（先释放已建的 shared_ptr）。
    std::vector<ModelPart> parts;
    parts.reserve(data->subMeshes.size());
    std::size_t totalVertices = 0;
    std::size_t totalIndices = 0;
    for (const ModelSubMesh& subMesh : data->subMeshes) {
        auto mesh = Mesh::Create(subMesh.mesh);
        if (mesh == nullptr) {
            logFailure("子网格 GPU 上传失败", "（图形后端是否已就绪？）");
            return nullptr;
        }
        ModelPart part;
        part.mesh = std::move(mesh);
        part.materialIndex = subMesh.materialIndex < materialSlots.size()
                                 ? subMesh.materialIndex
                                 : 0u;
        part.localTransform = subMesh.localTransform;
        totalVertices += part.mesh->VertexCount();
        totalIndices += part.mesh->IndexCount();
        parts.push_back(std::move(part));
    }

    auto model = Model::Create(std::move(parts), std::move(materialSlots), data->boundsMin,
                               data->boundsMax);
    if (model == nullptr) {
        logFailure("模型创建失败（没有有效子网格）", "");
        return nullptr;
    }

    const std::size_t subMeshCount = model->Parts().size();
    const std::size_t materialCount = model->Materials().size();
    const auto [it, inserted] = storage.models.emplace(key, std::move(model));
    (void)inserted;
    const Model& stored = *it->second;
    GS_LOG_INFO("模型已加载: {} | 子网格 {} 顶点 {} 索引 {} 材质 {} 包围盒 [{:.2f},{:.2f},{:.2f}]~"
                "[{:.2f},{:.2f},{:.2f}]",
                key, subMeshCount, totalVertices, totalIndices, materialCount,
                stored.BoundsMin().x, stored.BoundsMin().y, stored.BoundsMin().z,
                stored.BoundsMax().x, stored.BoundsMax().y, stored.BoundsMax().z);
    return it->second.get();
}

bool ModelCache::Has(std::string_view path) {
    const std::string key = model_util::NormalizePath(path);
    return Storage().models.find(key) != Storage().models.end();
}

void ModelCache::Clear() {
    ModelCacheStorage& storage = Storage();
    storage.models.clear();
    storage.loggedFailures.clear();
}

std::size_t ModelCache::Count() noexcept {
    return Storage().models.size();
}

} // namespace gs
