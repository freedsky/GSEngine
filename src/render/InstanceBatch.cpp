#include "render/InstanceBatch.h"

#include <algorithm>
#include <cstddef>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gs {
namespace {

struct GroupKey {
    const void* mesh = nullptr;
    const void* texture = nullptr;
    LightSelection selection{};

    [[nodiscard]] bool operator==(const GroupKey& other) const noexcept {
        return mesh == other.mesh && texture == other.texture && selection == other.selection;
    }
};

struct GroupKeyHash {
    [[nodiscard]] std::size_t operator()(const GroupKey& key) const noexcept {
        const std::size_t h1 = std::hash<const void*>{}(key.mesh);
        const std::size_t h2 = std::hash<const void*>{}(key.texture);
        std::size_t seed = h1 ^ (h2 * 0x9e3779b97f4a7c15ull + (h1 << 6) + (h1 >> 2));
        seed ^= std::hash<u32>{}(key.selection.count) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
        for (u32 i = 0; i < key.selection.count && i < kMaxSelectedLights; ++i) {
            seed ^= std::hash<u16>{}(key.selection.indices[i]) + 0x9e3779b9u + (seed << 6) +
                    (seed >> 2);
        }
        return seed;
    }
};

// 仅 (mesh, texture) 的分组键：用于统计选光造成的额外拆批。
struct MeshTextureKey {
    const void* mesh = nullptr;
    const void* texture = nullptr;

    [[nodiscard]] bool operator==(const MeshTextureKey& other) const noexcept {
        return mesh == other.mesh && texture == other.texture;
    }
};

struct MeshTextureKeyHash {
    [[nodiscard]] std::size_t operator()(const MeshTextureKey& key) const noexcept {
        const std::size_t h1 = std::hash<const void*>{}(key.mesh);
        const std::size_t h2 = std::hash<const void*>{}(key.texture);
        return h1 ^ (h2 * 0x9e3779b97f4a7c15ull + (h1 << 6) + (h1 >> 2));
    }
};

} // namespace

BatchBuildResult MeshBatchBuilder::Build(std::vector<PendingMeshDraw> draws,
                                          std::size_t maxInstancesPerBatch) {
    BatchBuildResult result;
    if (maxInstancesPerBatch == 0) {
        maxInstancesPerBatch = kDefaultMaxInstancesPerBatch;
    }

    // 按首次出现顺序分组（不依赖指针大小排序 → 跨进程/跨后端结果一致）。
    std::vector<GroupKey> groupOrder;
    std::unordered_map<GroupKey, std::size_t, GroupKeyHash> groupIndex;
    std::unordered_map<MeshTextureKey, std::size_t, MeshTextureKeyHash> meshTextureGroups;
    std::vector<std::vector<MeshInstance>> groupInstances;

    for (const PendingMeshDraw& draw : draws) {
        if (draw.mesh == nullptr || draw.texture == nullptr) {
            continue;
        }
        ++result.submitted;
        const GroupKey key{draw.mesh, draw.texture, draw.selection};
        auto [it, inserted] = groupIndex.emplace(key, groupOrder.size());
        if (inserted) {
            // 同一 (mesh, texture) 的第 2 个及以后选光分组：选光导致的额外拆批。
            if (++meshTextureGroups[MeshTextureKey{draw.mesh, draw.texture}] > 1) {
                ++result.lightSplitBatches;
            }
            groupOrder.push_back(key);
            groupInstances.emplace_back();
        }
        MeshInstance instance;
        instance.model = draw.model;
        instance.tint = draw.tint;
        groupInstances[it->second].push_back(instance);
    }

    for (std::size_t group = 0; group < groupOrder.size(); ++group) {
        const GroupKey& key = groupOrder[group];
        const std::vector<MeshInstance>& instances = groupInstances[group];
        for (std::size_t begin = 0; begin < instances.size(); begin += maxInstancesPerBatch) {
            const std::size_t count = std::min(maxInstancesPerBatch, instances.size() - begin);
            MeshBatch batch;
            batch.mesh = static_cast<const Mesh*>(key.mesh);
            batch.texture = static_cast<const ITexture*>(key.texture);
            batch.selection = key.selection;
            batch.instances.assign(instances.begin() + static_cast<std::ptrdiff_t>(begin),
                                   instances.begin() + static_cast<std::ptrdiff_t>(begin + count));
            if (count >= 2) {
                ++result.instancedBatches;
                result.instancedInstances += count;
            }
            result.batches.push_back(std::move(batch));
        }
    }
    return result;
}

InstanceUploadPlan MeshBatchBuilder::BuildUploadPlan(const BatchBuildResult& built) {
    InstanceUploadPlan plan;
    plan.instances.reserve(built.instancedInstances);
    plan.firstInstanceByBatch.assign(built.batches.size(), 0);
    for (std::size_t i = 0; i < built.batches.size(); ++i) {
        const MeshBatch& batch = built.batches[i];
        if (batch.instances.size() < 2) {
            continue;
        }
        plan.firstInstanceByBatch[i] = static_cast<u32>(plan.instances.size());
        plan.instances.insert(plan.instances.end(), batch.instances.begin(), batch.instances.end());
    }
    return plan;
}

} // namespace gs
