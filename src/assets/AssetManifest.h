#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include "core/Types.h"

namespace gs {

// ---- AssetRef（T1-B+）-------------------------------------------------------
// 稳定资源引用：优先用 GUID（id），无 id 时回退到路径（兼容旧存档 / 未登记资产）。
struct AssetRef {
    std::string id;   // "guid:xxxxxxxx" 或空
    std::string path; // 回退路径（相对资源根或绝对）

    [[nodiscard]] bool Empty() const noexcept { return id.empty() && path.empty(); }
};

// ---- AssetManifest（T1-B+）--------------------------------------------------
// 资源稳定标识表：guid ↔ path 的确定性映射（落 assets/manifest.json）。
// 纯数据、不读图像、不碰 GPU；由资产层/工具维护，ResourceBinder/加载器据此把 guid 解析为路径。
// 写出按 guid 排序，保证版本管理与协作 diff 干净、可逐字节复现。
class AssetManifest {
public:
    bool LoadFromFile(std::string_view manifestPath); // 不存在/解析失败返回 false（保持为空）
    bool SaveToFile(std::string_view manifestPath) const; // 确定性写出

    void Clear();

    // 登记/更新一条映射（幂等）。id 或 path 为空返回 false。
    bool AddOrUpdate(const std::string& id, const std::string& path);

    [[nodiscard]] std::string PathOf(std::string_view id) const; // 找不到返回空串
    [[nodiscard]] std::string IdOf(std::string_view path) const; // 找不到返回空串
    [[nodiscard]] bool HasId(std::string_view id) const;
    [[nodiscard]] usize Count() const noexcept { return m_IdToPath.size(); }

    // 为路径分配稳定 guid：已有则返回现有；否则按路径确定性地生成并登记（碰撞自动加后缀）。
    [[nodiscard]] std::string EnsureId(const std::string& path);

private:
    std::unordered_map<std::string, std::string> m_IdToPath; // guid -> path
    std::unordered_map<std::string, std::string> m_PathToId; // path -> guid
};

} // namespace gs
