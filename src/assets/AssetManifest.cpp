#include "assets/AssetManifest.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace gs {
namespace {

// 由路径确定性生成 guid（FNV-1a 64）。仅用于"首次分配"；一旦登记进 manifest，
// 就由 `id -> path` 持久化保证稳定（改路径只需更新 manifest 的 path，guid 不变）。
std::string MakeGuidFromPath(const std::string& path) {
    unsigned long long hash = 1469598103934665603ull;
    for (unsigned char c : path) {
        hash ^= static_cast<unsigned long long>(c);
        hash *= 1099511628211ull;
    }
    char buffer[32] = {0};
    std::snprintf(buffer, sizeof(buffer), "guid:%016llx", hash);
    return std::string(buffer);
}

} // namespace

bool AssetManifest::LoadFromFile(std::string_view manifestPath) {
    Clear();
    if (manifestPath.empty()) {
        return false;
    }
    std::ifstream input(std::string(manifestPath), std::ios::binary);
    if (!input) {
        return false;
    }
    nlohmann::json root;
    try {
        input >> root;
    } catch (const std::exception&) {
        Clear();
        return false;
    }
    const auto assetsIt = root.find("assets");
    if (assetsIt == root.end() || !assetsIt->is_object()) {
        return false;
    }
    for (auto it = assetsIt->begin(); it != assetsIt->end(); ++it) {
        if (it.value().is_string()) {
            AddOrUpdate(it.key(), it.value().get<std::string>());
        }
    }
    return true;
}

bool AssetManifest::SaveToFile(std::string_view manifestPath) const {
    if (manifestPath.empty()) {
        return false;
    }
    // 按 guid 排序写出，保证确定性。
    std::vector<std::pair<std::string, std::string>> entries(m_IdToPath.begin(), m_IdToPath.end());
    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    nlohmann::json assets = nlohmann::json::object();
    for (const auto& [id, path] : entries) {
        assets[id] = path;
    }
    nlohmann::json root;
    root["version"] = 1;
    root["assets"] = std::move(assets);

    std::ofstream output(std::string(manifestPath), std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }
    output << root.dump(2) << "\n";
    return output.good();
}

void AssetManifest::Clear() {
    m_IdToPath.clear();
    m_PathToId.clear();
}

bool AssetManifest::AddOrUpdate(const std::string& id, const std::string& path) {
    if (id.empty() || path.empty()) {
        return false;
    }
    // 若该 path 已绑定到另一个 id，先摘除旧绑定，避免一对多。
    const auto existing = m_PathToId.find(path);
    if (existing != m_PathToId.end() && existing->second != id) {
        m_IdToPath.erase(existing->second);
    }
    // 若该 id 已指向另一个 path，先摘除旧 path 的反向索引。
    const auto idIt = m_IdToPath.find(id);
    if (idIt != m_IdToPath.end() && idIt->second != path) {
        m_PathToId.erase(idIt->second);
    }
    m_IdToPath[id] = path;
    m_PathToId[path] = id;
    return true;
}

std::string AssetManifest::PathOf(std::string_view id) const {
    const auto it = m_IdToPath.find(std::string(id));
    return it == m_IdToPath.end() ? std::string{} : it->second;
}

std::string AssetManifest::IdOf(std::string_view path) const {
    const auto it = m_PathToId.find(std::string(path));
    return it == m_PathToId.end() ? std::string{} : it->second;
}

bool AssetManifest::HasId(std::string_view id) const {
    return m_IdToPath.find(std::string(id)) != m_IdToPath.end();
}

std::string AssetManifest::EnsureId(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    const std::string existing = IdOf(path);
    if (!existing.empty()) {
        return existing;
    }
    std::string id = MakeGuidFromPath(path);
    // 碰撞（不同 path 同 hash）：加序号后缀直到唯一。
    int suffix = 1;
    while (HasId(id) && PathOf(id) != path) {
        id = MakeGuidFromPath(path) + "_" + std::to_string(suffix++);
    }
    AddOrUpdate(id, path);
    return id;
}

} // namespace gs
