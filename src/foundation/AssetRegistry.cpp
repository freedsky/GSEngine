#include "foundation/AssetRegistry.h"

#include <algorithm>
#include <functional>
#include <utility>

namespace gs {

bool AssetRegistry::Register(const AssetKey& key) {
    if (key.empty()) {
        return false;
    }
    if (m_Records.find(key) != m_Records.end()) {
        return false;
    }
    Record record;
    record.key = key;
    m_Records.emplace(key, std::move(record));
    return true;
}

bool AssetRegistry::Has(const AssetKey& key) const {
    return m_Records.find(key) != m_Records.end();
}

const AssetRegistry::Record* AssetRegistry::Find(const AssetKey& key) const {
    const auto it = m_Records.find(key);
    return it == m_Records.end() ? nullptr : &it->second;
}

void AssetRegistry::SetState(const AssetKey& key, AssetState state) {
    Register(key);
    m_Records.at(key).state = state;
}

AssetState AssetRegistry::StateOf(const AssetKey& key) const {
    const Record* record = Find(key);
    return record == nullptr ? AssetState::Unloaded : record->state;
}

int AssetRegistry::AddRef(const AssetKey& key) {
    Register(key);
    return ++m_Records.at(key).refCount;
}

int AssetRegistry::Release(const AssetKey& key) {
    const auto it = m_Records.find(key);
    if (it == m_Records.end()) {
        return 0;
    }
    if (it->second.refCount > 0) {
        --it->second.refCount;
    }
    return it->second.refCount;
}

int AssetRegistry::RefCount(const AssetKey& key) const {
    const Record* record = Find(key);
    return record == nullptr ? 0 : record->refCount;
}

bool AssetRegistry::AddDependency(const AssetKey& key, const AssetKey& dep) {
    if (key.empty() || dep.empty() || key == dep) {
        return false;
    }
    Register(key);
    Register(dep);
    auto& deps = m_Records.at(key).dependencies;
    if (std::find(deps.begin(), deps.end(), dep) == deps.end()) {
        deps.push_back(dep);
    }
    m_Dependents[dep].insert(key);
    return true;
}

bool AssetRegistry::HasCycle() const {
    // 三色标记 DFS：0=未访问 1=访问中 2=已访问。
    std::unordered_map<AssetKey, int> color;
    std::function<bool(const AssetKey&)> visit = [&](const AssetKey& key) -> bool {
        int& c = color[key];
        if (c == 1) {
            return true; // 回到访问中的节点 -> 有环
        }
        if (c == 2) {
            return false;
        }
        c = 1;
        const Record* record = Find(key);
        if (record != nullptr) {
            for (const AssetKey& dep : record->dependencies) {
                if (visit(dep)) {
                    return true;
                }
            }
        }
        c = 2;
        return false;
    };
    for (const auto& [key, record] : m_Records) {
        (void)record;
        if (visit(key)) {
            return true;
        }
    }
    return false;
}

std::vector<AssetKey> AssetRegistry::UnloadUnused() {
    std::vector<AssetKey> removed;
    std::vector<AssetKey> queue;
    for (const auto& [key, record] : m_Records) {
        if (record.refCount == 0 && record.state == AssetState::Ready) {
            queue.push_back(key);
        }
    }

    while (!queue.empty()) {
        const AssetKey key = queue.back();
        queue.pop_back();
        const auto it = m_Records.find(key);
        if (it == m_Records.end()) {
            continue; // 已被前面的级联移除
        }
        // 拷贝依赖列表与反向依赖引用，随后移除本条记录。
        const std::vector<AssetKey> deps = it->second.dependencies;
        m_Records.erase(it);
        removed.push_back(key);

        // 从各依赖的反向表里摘除本 key。
        for (const AssetKey& dep : deps) {
            auto depIt = m_Dependents.find(dep);
            if (depIt == m_Dependents.end()) {
                continue;
            }
            depIt->second.erase(key);
            // 若该依赖不再被任何剩余资产引用，且自身零引用且 Ready -> 级联回收。
            const auto recIt = m_Records.find(dep);
            if (depIt->second.empty() && recIt != m_Records.end() &&
                recIt->second.refCount == 0 && recIt->second.state == AssetState::Ready) {
                queue.push_back(dep);
            }
        }
        m_Dependents.erase(key);
    }
    return removed;
}

// ---- AssetHandle ----

AssetHandle::AssetHandle(AssetRegistry& registry, AssetKey key)
    : m_Registry(&registry), m_Key(std::move(key)) {
    if (!m_Key.empty()) {
        m_Registry->AddRef(m_Key);
    }
}

AssetHandle::~AssetHandle() {
    Reset();
}

AssetHandle::AssetHandle(AssetHandle&& other) noexcept
    : m_Registry(other.m_Registry), m_Key(std::move(other.m_Key)) {
    other.m_Registry = nullptr;
    other.m_Key.clear();
}

AssetHandle& AssetHandle::operator=(AssetHandle&& other) noexcept {
    if (this != &other) {
        Reset();
        m_Registry = other.m_Registry;
        m_Key = std::move(other.m_Key);
        other.m_Registry = nullptr;
        other.m_Key.clear();
    }
    return *this;
}

void AssetHandle::Reset() {
    if (m_Registry != nullptr && !m_Key.empty()) {
        m_Registry->Release(m_Key);
    }
    m_Registry = nullptr;
    m_Key.clear();
}

} // namespace gs
