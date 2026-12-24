#include "foundation/AssetManager.h"

#include <string>
#include <vector>

#include "core/Log.h"
#include "foundation/ResourceManager.h"

namespace gs {

AssetHandle AssetManager::AcquireTexture(std::string_view path) {
    const std::string key(path);
    if (key.empty()) {
        return AssetHandle{};
    }
    const AssetState before = m_Registry.StateOf(key);
    AssetHandle handle(m_Registry, key); // AddRef（构造即 +1）
    if (before != AssetState::Ready && before != AssetState::Loading) {
        const ITexture* texture = m_Resources.LoadTexture(key);
        m_Registry.SetState(key, texture != nullptr ? AssetState::Ready : AssetState::Failed);
        if (texture != nullptr) {
            GS_LOG_INFO("AssetManager: 已加载纹理 '{}'（refCount={}）", key,
                        m_Registry.RefCount(key));
        } else {
            GS_LOG_WARN("AssetManager: 纹理加载失败 '{}'（记为 Failed）", key);
        }
    }
    return handle;
}

std::size_t AssetManager::CollectGarbage() {
    const std::vector<AssetKey> removed = m_Registry.UnloadUnused();
    std::size_t freed = 0;
    for (const AssetKey& key : removed) {
        if (m_Resources.UnloadTexture(key)) {
            ++freed;
        }
    }
    if (!removed.empty()) {
        GS_LOG_INFO("AssetManager: 回收 {} 个资产（真实卸载纹理 {} 个）", removed.size(), freed);
    }
    return removed.size();
}

} // namespace gs
