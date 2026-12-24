#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gs {

// 资产键（沿用资源路径 / 未来 GUID 皆可）。
using AssetKey = std::string;

enum class AssetState {
    Unloaded,
    Loading,
    Ready,
    Failed,
};

// ---- AssetRegistry（T2-B 数据模型核心）--------------------------------------
// 资产登记 = 引用计数 + 依赖图 + 卸载记账。
// **纯数据、不碰 GPU、不读文件**：真实加载/上传由上层（ResourceManager / 异步加载器）
// 在加载前后更新 State 与 RefCount。这样可脱离图形设备单测，也为将来"异步 + 自动卸载"
// 提供统一账本（当前不接 GPU 卸载，属后续 B4）。
class AssetRegistry {
public:
    struct Record {
        AssetKey key;
        AssetState state = AssetState::Unloaded;
        int refCount = 0;
        std::vector<AssetKey> dependencies; // 本资产依赖的其它资产
    };

    // 登记（幂等）。返回是否新建。
    bool Register(const AssetKey& key);
    [[nodiscard]] bool Has(const AssetKey& key) const;
    [[nodiscard]] const Record* Find(const AssetKey& key) const;

    void SetState(const AssetKey& key, AssetState state);
    [[nodiscard]] AssetState StateOf(const AssetKey& key) const;

    // 引用计数：AddRef 未登记则先登记；Release 结果不低于 0。
    int AddRef(const AssetKey& key);
    int Release(const AssetKey& key);
    [[nodiscard]] int RefCount(const AssetKey& key) const;

    // 依赖：key 依赖 dep（两者自动登记）。自依赖返回 false。
    bool AddDependency(const AssetKey& key, const AssetKey& dep);
    // 依赖图是否成环（A→B→…→A）。
    [[nodiscard]] bool HasCycle() const;

    // 回收"引用计数为 0 且 Ready"的资产，并按依赖级联（被依赖者因此归零也一并回收）。
    // 返回本次回收的 key（含级联顺序）。仅做账本回收，不涉及 GPU（B4 再接真实释放）。
    std::vector<AssetKey> UnloadUnused();

    [[nodiscard]] std::size_t Count() const noexcept { return m_Records.size(); }

private:
    std::unordered_map<AssetKey, Record> m_Records;
    // 反向依赖：dep -> 依赖它的 key 集合（用于级联卸载）。
    std::unordered_map<AssetKey, std::unordered_set<AssetKey>> m_Dependents;
};

// RAII 引用句柄：构造 AddRef，析构/Reset 时 Release；可移动、不可拷贝。
class AssetHandle {
public:
    AssetHandle() = default;
    AssetHandle(AssetRegistry& registry, AssetKey key);
    ~AssetHandle();

    AssetHandle(const AssetHandle&) = delete;
    AssetHandle& operator=(const AssetHandle&) = delete;
    AssetHandle(AssetHandle&& other) noexcept;
    AssetHandle& operator=(AssetHandle&& other) noexcept;

    [[nodiscard]] const AssetKey& Key() const noexcept { return m_Key; }
    [[nodiscard]] bool Valid() const noexcept { return m_Registry != nullptr && !m_Key.empty(); }
    void Reset();

private:
    AssetRegistry* m_Registry = nullptr;
    AssetKey m_Key;
};

} // namespace gs
