#pragma once

// 存档管理器：结构完全由框架/项目定义，引擎不认识任何存档语义。
//
// 整档外壳（本类装配）：
//   {
//     "structureVersion": <int>,   // 存档结构版本（framework 维护，决定迁移链从哪起步）
//     "gameVersion": "<string>",   // 项目版本号（仅记录，供排查；不参与迁移判定）
//     "savedAt": "<ISO8601>",
//     "payload": { "<section>": { ... }, ... }
//   }
//
// 分工：
//   - 每个系统实现 ISaveFragment（一节），Save 写出自己的字段、Restore 读回；
//   - SaveManager 负责：装配外壳、原子落盘（写 .tmp → 原子替换）、读取校验、
//     从档内 structureVersion 逐级执行 N→N+1 迁移链，再把各节交还各 fragment；
//   - 文件读写复用 SDK platform/FileSystem（只提供无结构文本 IO）；
//     .tmp → 覆盖的原子替换在本类实现。
//
// 版本规则：
//   - kStructureVersion 是当前正式结构版本；改动任一 payload 分节结构 = +1 并登记 N→N+1 迁移；
//   - 迁移链只接受相邻跨度 N→N+1，缺失任一步则 Load 失败（不猜近似版本）；
//   - 档内版本高于当前目标版本 → 拒绝（来自更新版本）；
//   - 构造函数可显式指定目标结构版本（默认 kStructureVersion），用于迁移演练/测试。

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace jrpg {

// 每个系统实现一节；Section 名非空且全局唯一。
class ISaveFragment {
public:
    virtual ~ISaveFragment() = default;
    virtual std::string Section() const = 0;
    virtual void Save(nlohmann::json& out) const = 0;
    // fromVersion = 档内原始 structureVersion（迁移执行前）；迁移后的 payload 已是最新结构。
    virtual void Restore(const nlohmann::json& section, int fromVersion) = 0;
};

class SaveManager {
public:
    static constexpr int kStructureVersion = 1;
    static constexpr int kMaxSlots = 3;

    using MigrateFn = std::function<bool(nlohmann::json& payload, std::string* error)>;

    explicit SaveManager(int targetStructureVersion = kStructureVersion);
    ~SaveManager() = default;
    SaveManager(const SaveManager&) = delete;
    SaveManager& operator=(const SaveManager&) = delete;

    // 存档目录（UTF-8，'/' 分隔）；默认 "assets/saves"（相对工作目录）。变更不影响已注册片段。
    void SetDirectory(std::string directory);
    [[nodiscard]] const std::string& Directory() const noexcept { return m_Directory; }

    [[nodiscard]] int TargetStructureVersion() const noexcept { return m_TargetVersion; }

    // 注册存档分节；空指针 / Section 名为空 / 重名返回 false 并写 error。
    bool RegisterFragment(ISaveFragment& fragment, std::string* error = nullptr);
    void ClearFragments() noexcept { m_Fragments.clear(); }

    // 登记相邻版本迁移 fromVersion → fromVersion+1；重复或非相邻返回 false。
    bool RegisterMigration(int fromVersion, int toVersion, MigrateFn migrate,
                           std::string* error = nullptr);

    [[nodiscard]] static bool IsValidSlot(int slot) noexcept;
    // 槽文件路径；槽号非法返回空串。
    [[nodiscard]] std::string SlotPath(int slot) const;

    // 装配整档并原子落盘（成功覆盖旧档）。失败时 error 写原因，旧档保持原样。
    bool Save(int slot, std::string_view gameVersion, std::string* error = nullptr);

    // 读档：校验外壳 → 执行迁移链 → 逐节 Restore。任一步失败返回 false 且不调用任何 Restore。
    bool Load(int slot, int* fromVersion = nullptr, std::string* error = nullptr);

    // 只读外壳（不迁移、不 Restore）；输出参数均可为空。
    bool Peek(int slot, nlohmann::json* payload = nullptr, int* version = nullptr,
              std::string* savedAt = nullptr, std::string* gameVersion = nullptr,
              std::string* error = nullptr) const;

    [[nodiscard]] bool Exists(int slot) const;
    // 删除槽文件（不存在也返回 true，幂等）。
    bool Remove(int slot) const;

private:
    bool ReadEnvelope(int slot, nlohmann::json& root, std::string* error) const;
    bool ApplyMigrations(nlohmann::json& payload, int fromVersion, std::string* error) const;

    std::string m_Directory = "assets/saves";
    int m_TargetVersion = kStructureVersion;
    std::vector<ISaveFragment*> m_Fragments;
    std::map<int, MigrateFn> m_Migrations; // key = fromVersion（to 必为 from+1）
};

} // namespace jrpg
