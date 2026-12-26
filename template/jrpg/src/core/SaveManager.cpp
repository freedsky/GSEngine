#include "core/SaveManager.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "platform/FileSystem.h"

namespace jrpg {
namespace {

#if defined(_WIN32)
// UTF-8 → 宽字符路径：std::filesystem 在 Windows 上不能安全接收窄 std::string（代码页问题）。
std::filesystem::path Utf8Path(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) {
        return std::filesystem::path(utf8);
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                        static_cast<int>(utf8.size()), wide.data(), length);
    return std::filesystem::path(wide);
}
#else
std::filesystem::path Utf8Path(const std::string& utf8) {
    return std::filesystem::path(utf8);
}
#endif

bool EnsureDirectory(const std::string& utf8Directory, std::string* error) {
    std::error_code ec;
    std::filesystem::create_directories(Utf8Path(utf8Directory), ec);
    if (ec) {
        if (error != nullptr) {
            *error = "无法创建存档目录: " + utf8Directory + " (" + ec.message() + ")";
        }
        return false;
    }
    return true;
}

// 把 tmp 原子替换到 target（同目录 rename，失败时 target 原样保留）。
bool ReplaceAtomic(const std::string& tmpPath, const std::string& targetPath, std::string* error) {
#if defined(_WIN32)
    const std::wstring wideTmp = Utf8Path(tmpPath).wstring();
    const std::wstring wideTarget = Utf8Path(targetPath).wstring();
    if (!MoveFileExW(wideTmp.c_str(), wideTarget.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (error != nullptr) {
            *error = "原子替换存档失败: " + targetPath;
        }
        return false;
    }
    return true;
#else
    std::error_code ec;
    std::filesystem::rename(Utf8Path(tmpPath), Utf8Path(targetPath), ec);
    if (ec) {
        if (error != nullptr) {
            *error = "原子替换存档失败: " + targetPath + " (" + ec.message() + ")";
        }
        return false;
    }
    return true;
#endif
}

std::string NowIso8601() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char buffer[64] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S%z", &local);
    std::string text = buffer;
    if (text.size() >= 5) {
        text.insert(text.size() - 2, ":");
    }
    return text;
}

bool CheckEnvelope(const nlohmann::json& root, int& structureVersion, std::string& gameVersion,
                   std::string& savedAt, const nlohmann::json*& payload, std::string* error) {
    auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (!root.is_object()) {
        return fail("存档顶层必须是 JSON 对象");
    }
    const auto versionIt = root.find("structureVersion");
    if (versionIt == root.end() || !versionIt->is_number_integer()) {
        return fail("存档缺少整数字段 structureVersion");
    }
    structureVersion = versionIt->get<int>();
    if (structureVersion < 1) {
        return fail("存档 structureVersion 非法: " + std::to_string(structureVersion));
    }
    const auto gameVersionIt = root.find("gameVersion");
    if (gameVersionIt == root.end() || !gameVersionIt->is_string()) {
        return fail("存档缺少字符串字段 gameVersion");
    }
    gameVersion = gameVersionIt->get<std::string>();
    const auto savedAtIt = root.find("savedAt");
    if (savedAtIt == root.end() || !savedAtIt->is_string()) {
        return fail("存档缺少字符串字段 savedAt");
    }
    savedAt = savedAtIt->get<std::string>();
    const auto payloadIt = root.find("payload");
    if (payloadIt == root.end() || !payloadIt->is_object()) {
        return fail("存档缺少对象字段 payload");
    }
    payload = &(*payloadIt);
    return true;
}

} // namespace

SaveManager::SaveManager(int targetStructureVersion) {
    if (targetStructureVersion >= 1) {
        m_TargetVersion = targetStructureVersion;
    }
}

void SaveManager::SetDirectory(std::string directory) {
    if (directory.empty()) {
        m_Directory = "assets/saves";
        return;
    }
    for (char& c : directory) {
        if (c == '\\') {
            c = '/';
        }
    }
    while (directory.size() > 1 && directory.back() == '/') {
        directory.pop_back();
    }
    m_Directory = std::move(directory);
}

bool SaveManager::RegisterFragment(ISaveFragment& fragment, std::string* error) {
    auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    const std::string section = fragment.Section();
    if (section.empty()) {
        return fail("存档分节名不能为空");
    }
    for (const ISaveFragment* existing : m_Fragments) {
        if (existing == &fragment) {
            return fail("存档分节重复注册: " + section);
        }
        if (existing->Section() == section) {
            return fail("存档分节名冲突: " + section);
        }
    }
    m_Fragments.push_back(&fragment);
    return true;
}

bool SaveManager::RegisterMigration(int fromVersion, int toVersion, MigrateFn migrate,
                                    std::string* error) {
    auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (!migrate) {
        return fail("迁移函数为空");
    }
    if (fromVersion < 1 || toVersion != fromVersion + 1) {
        return fail("迁移必须为相邻版本 N→N+1（收到 " + std::to_string(fromVersion) + "→" +
                    std::to_string(toVersion) + "）");
    }
    if (fromVersion >= m_TargetVersion) {
        return fail("迁移起点 " + std::to_string(fromVersion) + " 不低于当前结构版本 " +
                    std::to_string(m_TargetVersion));
    }
    if (m_Migrations.find(fromVersion) != m_Migrations.end()) {
        return fail("迁移已登记: " + std::to_string(fromVersion) + "→" +
                    std::to_string(toVersion));
    }
    m_Migrations.emplace(fromVersion, std::move(migrate));
    return true;
}

bool SaveManager::IsValidSlot(int slot) noexcept {
    return slot >= 1 && slot <= kMaxSlots;
}

std::string SaveManager::SlotPath(int slot) const {
    if (!IsValidSlot(slot)) {
        return {};
    }
    return m_Directory + "/slot" + std::to_string(slot) + ".sav";
}

bool SaveManager::Save(int slot, std::string_view gameVersion, std::string* error) {
    auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (!IsValidSlot(slot)) {
        return fail("槽号非法: " + std::to_string(slot) + "（有效 1.." +
                    std::to_string(kMaxSlots) + "）");
    }
    if (!EnsureDirectory(m_Directory, error)) {
        return false;
    }

    nlohmann::json payload = nlohmann::json::object();
    for (ISaveFragment* fragment : m_Fragments) {
        nlohmann::json section = nlohmann::json::object();
        fragment->Save(section);
        payload[fragment->Section()] = std::move(section);
    }

    nlohmann::json root = nlohmann::json::object();
    root["structureVersion"] = m_TargetVersion;
    root["gameVersion"] = std::string(gameVersion);
    root["savedAt"] = NowIso8601();
    root["payload"] = std::move(payload);

    const std::string path = SlotPath(slot);
    const std::string tmpPath = path + ".tmp";
    const std::string text = root.dump(2);
    if (!gs::FileSystem::WriteText(tmpPath, text)) {
        return fail("写入临时存档失败: " + tmpPath);
    }
    if (!ReplaceAtomic(tmpPath, path, error)) {
        (void)gs::FileSystem::RemoveFile(tmpPath);
        return false;
    }
    return true;
}

bool SaveManager::ReadEnvelope(int slot, nlohmann::json& root, std::string* error) const {
    auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (!IsValidSlot(slot)) {
        return fail("槽号非法: " + std::to_string(slot));
    }
    const std::string path = SlotPath(slot);
    // 空槽是正常状态，先判存在，避免用引擎 FileSystem 读不存在文件时打 ERROR 日志。
    if (!gs::FileSystem::Exists(path)) {
        return fail("存档不存在: " + path);
    }
    const std::optional<std::string> text = gs::FileSystem::ReadText(path);
    if (!text) {
        return fail("存档无法读取: " + path);
    }
    root = nlohmann::json::parse(*text, nullptr, false);
    if (root.is_discarded()) {
        return fail("存档 JSON 解析失败: " + path);
    }
    return true;
}

bool SaveManager::ApplyMigrations(nlohmann::json& payload, int fromVersion,
                                  std::string* error) const {
    int version = fromVersion;
    while (version < m_TargetVersion) {
        const auto it = m_Migrations.find(version);
        if (it == m_Migrations.end()) {
            if (error != nullptr) {
                *error = "缺少存档迁移: " + std::to_string(version) + "→" +
                         std::to_string(version + 1);
            }
            return false;
        }
        std::string migrateError;
        if (!it->second(payload, &migrateError)) {
            if (error != nullptr) {
                *error = "存档迁移失败 " + std::to_string(version) + "→" +
                         std::to_string(version + 1) + (migrateError.empty() ? "" : ": " + migrateError);
            }
            return false;
        }
        ++version;
    }
    return true;
}

bool SaveManager::Load(int slot, int* fromVersion, std::string* error) {
    nlohmann::json root;
    if (!ReadEnvelope(slot, root, error)) {
        return false;
    }

    int storedVersion = 0;
    std::string gameVersion;
    std::string savedAt;
    const nlohmann::json* payload = nullptr;
    if (!CheckEnvelope(root, storedVersion, gameVersion, savedAt, payload, error)) {
        return false;
    }
    (void)gameVersion;
    (void)savedAt;
    if (storedVersion > m_TargetVersion) {
        if (error != nullptr) {
            *error = "存档来自更新版本（structureVersion=" + std::to_string(storedVersion) +
                     "，当前 " + std::to_string(m_TargetVersion) + "）";
        }
        return false;
    }

    nlohmann::json migrated = *payload;
    if (!ApplyMigrations(migrated, storedVersion, error)) {
        return false;
    }

    // 先校验所有已注册分节都存在，再逐节 Restore：避免后半段失败留下半恢复状态。
    for (ISaveFragment* fragment : m_Fragments) {
        if (!migrated.contains(fragment->Section())) {
            if (error != nullptr) {
                *error = "存档缺少分节: " + fragment->Section();
            }
            return false;
        }
    }
    for (ISaveFragment* fragment : m_Fragments) {
        fragment->Restore(migrated.at(fragment->Section()), storedVersion);
    }
    if (fromVersion != nullptr) {
        *fromVersion = storedVersion;
    }
    return true;
}

bool SaveManager::Peek(int slot, nlohmann::json* payload, int* version, std::string* savedAt,
                       std::string* gameVersion, std::string* error) const {
    nlohmann::json root;
    if (!ReadEnvelope(slot, root, error)) {
        return false;
    }
    int storedVersion = 0;
    std::string outGameVersion;
    std::string outSavedAt;
    const nlohmann::json* outPayload = nullptr;
    if (!CheckEnvelope(root, storedVersion, outGameVersion, outSavedAt, outPayload, error)) {
        return false;
    }
    if (payload != nullptr) {
        *payload = *outPayload;
    }
    if (version != nullptr) {
        *version = storedVersion;
    }
    if (savedAt != nullptr) {
        *savedAt = outSavedAt;
    }
    if (gameVersion != nullptr) {
        *gameVersion = outGameVersion;
    }
    return true;
}

bool SaveManager::Exists(int slot) const {
    if (!IsValidSlot(slot)) {
        return false;
    }
    return gs::FileSystem::Exists(SlotPath(slot));
}

bool SaveManager::Remove(int slot) const {
    if (!IsValidSlot(slot)) {
        return false;
    }
    const std::string path = SlotPath(slot);
    if (!gs::FileSystem::Exists(path)) {
        return true;
    }
    return gs::FileSystem::RemoveFile(path);
}

} // namespace jrpg
