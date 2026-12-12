#include "framework/save/SaveGame.h"

#include "framework/save/SaveMigrations.h"

#include "assets/AssetPaths.h"
#include "core/Log.h"

#include <chrono>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace eva {
namespace {

namespace fs = std::filesystem;

// 测试覆盖目录。空 = 走 assets/saves。
//
// 用全局字符串而不是构造参数，是因为 SaveGame 全是静态函数、没有对象可携带状态。
// 唯一的代价是它不是一个可重入的"实例"——但存档设施本来就是进程级单例语义。
std::string g_TestDirectory;

std::string DefaultDirectory() {
    const std::string path = AssetPaths::PathOf("saves");
    if (path.empty()) {
        return {};
    }
    return path + "/";
}

// "YYYY-MM-DD HH:MM:SS"，本地时区。
//
// 不用 ISO8601 / UTC：这个字段唯一的用途是存档界面显示"哪一份更新"，
// 玩家看到自己钟表上的时间才有意义。跨时区比较不在需求里。
std::string TimestampNow() {
    const auto now =
        std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return std::format("{:%Y-%m-%d %H:%M:%S}", now);
}

} // namespace

const char* SaveResultName(SaveResult result) noexcept {
    switch (result) {
        case SaveResult::Ok: return "成功";
        case SaveResult::BadSlot: return "槽号越界";
        case SaveResult::BadPayload: return "payload 不是对象";
        case SaveResult::NotFound: return "空槽";
        case SaveResult::Unreadable: return "文件打不开";
        case SaveResult::BadJson: return "存档不是合法 JSON";
        case SaveResult::BadEnvelope: return "存档外壳缺损";
        case SaveResult::UnsupportedVersion: return "存档版本不支持";
        case SaveResult::WriteFailed: return "写入失败";
    }
    return "未知";
}

bool SaveGame::IsValidSlot(int slot) noexcept {
    return slot >= 1 && slot <= kSlotCount;
}

std::string SaveGame::Directory() {
    if (!g_TestDirectory.empty()) {
        if (g_TestDirectory.back() != '/' && g_TestDirectory.back() != '\\') {
            return g_TestDirectory + "/";
        }
        return g_TestDirectory;
    }
    return DefaultDirectory();
}

std::string SaveGame::SlotPath(int slot) {
    if (!IsValidSlot(slot)) {
        return {};
    }
    const std::string dir = Directory();
    if (dir.empty()) {
        return {};
    }
    return std::format("{}slot{}.sav", dir, slot);
}

bool SaveGame::Exists(int slot) {
    const std::string path = SlotPath(slot);
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    return fs::exists(fs::path(path), ec) && !ec;
}

SaveResult SaveGame::Write(int slot, const nlohmann::json& payload) {
    if (!IsValidSlot(slot)) {
        return SaveResult::BadSlot;
    }
    if (!payload.is_object()) {
        return SaveResult::BadPayload;
    }

    const std::string path = SlotPath(slot);
    if (path.empty()) {
        EVA_LOG_ERROR("存档: 资源根目录不可用，定位不到 saves/");
        return SaveResult::WriteFailed;
    }

    // 先建目录。让失败在这里显式暴露，而不是等 ofstream 静默打不开。
    std::error_code ec;
    fs::create_directories(fs::path(Directory()), ec);
    if (ec) {
        EVA_LOG_ERROR("存档: 建目录 {} 失败 —— {}", Directory(), ec.message());
        return SaveResult::WriteFailed;
    }

    nlohmann::json shell;
    shell["version"] = kVersion;
    shell["savedAt"] = TimestampNow();
    shell["payload"] = payload;

    // dump(2) 而不是 dump()：存档要能被人打开读，这是选 JSON 的全部意义。
    // 省下的几百字节不值得让手改存档变成折磨。
    std::string text;
    try {
        text = shell.dump(2);
    } catch (const std::exception& error) {
        // payload 里混进 NaN/Inf 这类非有限浮点时 dump 会抛。
        // 不接住的话，异常会从 OnUpdate 一路冒到主循环。
        EVA_LOG_ERROR("存档: payload 无法序列化 —— {}", error.what());
        return SaveResult::BadPayload;
    }

    const std::string tmpPath = path + ".tmp";

    {
        // 显式作用域：**close 必须发生在 rename 之前**。
        // Windows 上被打开的文件 rename 会失败（POSIX 允许），
        // 这是"原子写在两个平台上不能共用一份代码"的唯一实际差异。
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            EVA_LOG_ERROR("存档: 打不开临时文件 {}", tmpPath);
            return SaveResult::WriteFailed;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) {
            EVA_LOG_ERROR("存档: 写 {} 失败（磁盘满或权限不足）", tmpPath);
            return SaveResult::WriteFailed;
        }
    }

    fs::rename(fs::path(tmpPath), fs::path(path), ec);
    if (ec) {
        EVA_LOG_ERROR("存档: rename {} → {} 失败 —— {}", tmpPath, path, ec.message());
        return SaveResult::WriteFailed;
    }
    return SaveResult::Ok;
}

SaveResult SaveGame::Peek(int slot, int& version, nlohmann::json& payload,
                          std::string* savedAt) {
    if (!IsValidSlot(slot)) {
        return SaveResult::BadSlot;
    }
    const std::string path = SlotPath(slot);
    if (path.empty()) {
        return SaveResult::NotFound;
    }

    std::error_code ec;
    if (!fs::exists(fs::path(path), ec) || ec) {
        return SaveResult::NotFound;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return SaveResult::Unreadable;
    }
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    in.close();

    // allow_exceptions = false：坏文件必须变成返回值，不能抛到调用方。
    // 这是"读一个玩家手改坏的存档"最常见的场景。
    const nlohmann::json shell = nlohmann::json::parse(text, nullptr, false);
    if (shell.is_discarded()) {
        return SaveResult::BadJson;
    }
    if (!shell.is_object()) {
        return SaveResult::BadEnvelope;
    }

    const auto versionIt = shell.find("version");
    if (versionIt == shell.end() || !versionIt->is_number_integer()) {
        return SaveResult::BadEnvelope;
    }
    const auto payloadIt = shell.find("payload");
    if (payloadIt == shell.end() || !payloadIt->is_object()) {
        return SaveResult::BadEnvelope;
    }

    // 先全部校验、最后才写出参：失败时调用方的三个变量一个都不动。
    // 与 Read 的"失败不改 out"是同一条纪律——半填的出参比完全没填更难查。
    version = versionIt->get<int>();
    payload = *payloadIt;
    if (savedAt != nullptr) {
        const auto savedIt = shell.find("savedAt");
        *savedAt = (savedIt != shell.end() && savedIt->is_string())
                       ? savedIt->get<std::string>()
                       : std::string{};
    }
    return SaveResult::Ok;
}

SaveResult SaveGame::Read(int slot, nlohmann::json& out) {
    int version = 0;
    nlohmann::json payload;
    const SaveResult peek = Peek(slot, version, payload, nullptr);
    if (peek != SaveResult::Ok) {
        return peek;
    }

    // 版本闸门只在 Read 做，Peek 不做。
    // Peek 的用途是列出槽位：一份来自更新版本引擎的存档也应该能被列出来，
    // 界面显示"版本不支持"而不是"空槽"——否则玩家会以为存档丢了。
    std::string error;
    if (!MigrateSave(payload, version, kVersion, &error)) {
        EVA_LOG_WARN("存档: 槽 {} 版本 v{} 无法迁到 v{} —— {}", slot, version, kVersion, error);
        return SaveResult::UnsupportedVersion;
    }

    out = std::move(payload);
    return SaveResult::Ok;
}

bool SaveGame::Delete(int slot) {
    const std::string path = SlotPath(slot);
    if (path.empty()) {
        return false;
    }

    std::error_code ec;
    fs::remove(fs::path(path), ec);
    // 文件本来不存在时 remove 返回 false 但不设 ec —— 幂等语义正是这里要的。
    if (ec) {
        EVA_LOG_WARN("存档: 删除 {} 失败 —— {}", path, ec.message());
        return false;
    }
    return true;
}

void SaveGame::SetDirectoryForTests(std::string directory) {
    g_TestDirectory = std::move(directory);
}

} // namespace eva
