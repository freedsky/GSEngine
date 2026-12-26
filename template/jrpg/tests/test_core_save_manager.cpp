#include "TestHarness.h"
#include "Tests.h"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "core/SaveManager.h"
#include "platform/FileSystem.h"

namespace {

std::filesystem::path TempRoot() {
    return std::filesystem::temp_directory_path() / "gsjrpg_save_manager_test";
}

std::string Utf8(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

class PartyWriter final : public jrpg::ISaveFragment {
public:
    std::string Section() const override { return "party"; }
    void Save(nlohmann::json& out) const override {
        out["gold"] = gold;
        out["leader"] = leader;
    }
    void Restore(const nlohmann::json& section, int fromVersion) override {
        gold = section.value("gold", 0);
        leader = section.value("leader", std::string{});
        restoredFrom = fromVersion;
        ++restoreCalls;
    }

    int gold = 120;
    std::string leader = "Fei";
    int restoredFrom = -1;
    int restoreCalls = 0;
};

class PartyReader final : public jrpg::ISaveFragment {
public:
    std::string Section() const override { return "party"; }
    void Save(nlohmann::json& out) const override {
        out["coin"] = coin;
        out["leader"] = leader;
    }
    void Restore(const nlohmann::json& section, int fromVersion) override {
        coin = section.value("coin", 0);
        leader = section.value("leader", std::string{});
        restoredFrom = fromVersion;
        ++restoreCalls;
    }

    int coin = 0;
    std::string leader;
    int restoredFrom = -1;
    int restoreCalls = 0;
};

class QuestFragment final : public jrpg::ISaveFragment {
public:
    std::string Section() const override { return "quest"; }
    void Save(nlohmann::json& out) const override { out["progress"] = progress; }
    void Restore(const nlohmann::json& section, int fromVersion) override {
        progress = section.value("progress", 0);
        restoredFrom = fromVersion;
        ++restoreCalls;
    }

    int progress = 40;
    int restoredFrom = -1;
    int restoreCalls = 0;
};

} // namespace

void RunSaveManagerTests() {
    tests::BeginTest("core/SaveManager");

    const std::filesystem::path root = TempRoot();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "saves", ec);
    const std::string saveDir = Utf8(root / "saves");

    // ---- 基本往返：两节写入 → 读出，外壳字段完整 ----
    jrpg::SaveManager writer;
    CHECK_INT_EQ(writer.TargetStructureVersion(), jrpg::SaveManager::kStructureVersion);
    writer.SetDirectory(saveDir);
    PartyWriter party;
    QuestFragment quest;
    std::string error;
    CHECK(writer.RegisterFragment(party, &error));
    CHECK(writer.RegisterFragment(quest, &error));
    CHECK(!writer.RegisterFragment(party, &error)); // 重复注册拒绝
    CHECK(!error.empty());
    CHECK(!jrpg::SaveManager::IsValidSlot(0));
    CHECK(jrpg::SaveManager::IsValidSlot(3));
    CHECK(!jrpg::SaveManager::IsValidSlot(4));
    CHECK(writer.SlotPath(1).find("slot1.sav") != std::string::npos);
    CHECK(writer.SlotPath(0).empty());

    error.clear();
    CHECK(!writer.Save(0, "1.0.0", &error));
    CHECK(!error.empty());
    CHECK(writer.Save(1, "1.0.0", &error));
    CHECK(writer.Exists(1));
    CHECK(!writer.Exists(2));

    int version = 0;
    std::string savedAt;
    std::string gameVersion;
    nlohmann::json payload = nlohmann::json::object();
    CHECK(writer.Peek(1, &payload, &version, &savedAt, &gameVersion, &error));
    CHECK_INT_EQ(version, 1);
    CHECK_STR_EQ(gameVersion, "1.0.0");
    CHECK(savedAt.find('T') != std::string::npos);
    CHECK_INT_EQ(payload.at("party").at("gold").get<int>(), 120);
    CHECK_STR_EQ(payload.at("party").at("leader").get<std::string>(), "Fei");
    CHECK_INT_EQ(payload.at("quest").at("progress").get<int>(), 40);

    // 外壳字段（原文）齐全。
    const std::optional<std::string> rawText = gs::FileSystem::ReadText(writer.SlotPath(1));
    CHECK(rawText.has_value());
    if (rawText) {
        const nlohmann::json rootJson = nlohmann::json::parse(*rawText);
        CHECK(rootJson.contains("structureVersion"));
        CHECK(rootJson.contains("gameVersion"));
        CHECK(rootJson.contains("savedAt"));
        CHECK(rootJson.contains("payload"));
        CHECK_INT_EQ(rootJson.at("structureVersion").get<int>(), 1);
    }

    jrpg::SaveManager reader;
    reader.SetDirectory(saveDir);
    PartyWriter partyRead;
    QuestFragment questRead;
    CHECK(reader.RegisterFragment(partyRead, &error));
    CHECK(reader.RegisterFragment(questRead, &error));
    int fromVersion = -1;
    CHECK(reader.Load(1, &fromVersion, &error));
    CHECK_INT_EQ(fromVersion, 1);
    CHECK_INT_EQ(partyRead.gold, 120);
    CHECK_STR_EQ(partyRead.leader, "Fei");
    CHECK_INT_EQ(partyRead.restoredFrom, 1);
    CHECK_INT_EQ(partyRead.restoreCalls, 1);
    CHECK_INT_EQ(questRead.progress, 40);
    CHECK_INT_EQ(questRead.restoreCalls, 1);

    // ---- 失败路径：缺文件 / 坏 JSON / 缺外壳字段 / 缺分节，均不触发 Restore ----
    jrpg::SaveManager probe;
    probe.SetDirectory(saveDir);
    PartyWriter probeParty;
    QuestFragment probeQuest;
    CHECK(probe.RegisterFragment(probeParty, &error));
    CHECK(probe.RegisterFragment(probeQuest, &error));

    error.clear();
    CHECK(!probe.Load(2, nullptr, &error)); // 空槽
    CHECK(!error.empty());
    CHECK_INT_EQ(probeParty.restoreCalls, 0);

    CHECK(gs::FileSystem::WriteText(probe.SlotPath(2), "{bad json"));
    error.clear();
    CHECK(!probe.Load(2, nullptr, &error));
    CHECK(!error.empty());
    CHECK_INT_EQ(probeParty.restoreCalls, 0);

    CHECK(gs::FileSystem::WriteText(probe.SlotPath(2),
                                    R"({"structureVersion": 1, "payload": {}})"));
    error.clear();
    CHECK(!probe.Load(2, nullptr, &error));
    CHECK(!error.empty());
    CHECK_INT_EQ(probeParty.restoreCalls, 0);

    CHECK(gs::FileSystem::WriteText(
        probe.SlotPath(2),
        R"({"structureVersion": 1, "gameVersion": "1.0.0", "savedAt": "2026-01-01T00:00:00+08:00",
            "payload": {"party": {"gold": 1, "leader": "X"}}})"));
    error.clear();
    CHECK(!probe.Load(2, nullptr, &error)); // 缺 quest 分节
    CHECK(!error.empty());
    CHECK_INT_EQ(probeParty.restoreCalls, 0);
    CHECK_INT_EQ(probeQuest.restoreCalls, 0);

    // 删除：存在删掉返回 true，重复删除/不存在也返回 true。
    CHECK(probe.Exists(2));
    CHECK(probe.Remove(2));
    CHECK(!probe.Exists(2));
    CHECK(probe.Remove(2));

    // ---- 迁移链：版本 1（gold）→ 版本 3（coin + 新分节字段） ----
    const std::string oldDir = Utf8(root / "migrate");
    jrpg::SaveManager oldWriter(1);
    oldWriter.SetDirectory(oldDir);
    // 旧结构 writer 写 gold 字段（用 PartyWriter 即可）。
    PartyWriter v1Party;
    v1Party.gold = 777;
    v1Party.leader = "Elly";
    QuestFragment v1Quest;
    v1Quest.progress = 9;
    CHECK(oldWriter.RegisterFragment(v1Party, &error));
    CHECK(oldWriter.RegisterFragment(v1Quest, &error));
    CHECK(oldWriter.Save(1, "0.9.0", &error));

    jrpg::SaveManager upgrader(3);
    upgrader.SetDirectory(oldDir);
    PartyReader newParty;
    QuestFragment newQuest;
    CHECK(upgrader.RegisterFragment(newParty, &error));
    CHECK(upgrader.RegisterFragment(newQuest, &error));

    // 未登记迁移：Load 失败且不 Restore。
    error.clear();
    CHECK(!upgrader.Load(1, nullptr, &error));
    CHECK(error.find("迁移") != std::string::npos);
    CHECK_INT_EQ(newParty.restoreCalls, 0);

    // 迁移必须相邻 N→N+1。
    CHECK(!upgrader.RegisterMigration(1, 3, [](nlohmann::json&, std::string*) { return true; }, &error));
    CHECK(!upgrader.RegisterMigration(0, 1, [](nlohmann::json&, std::string*) { return true; }, &error));

    std::vector<int> migrationSteps;
    CHECK(upgrader.RegisterMigration(
        1, 2,
        [&](nlohmann::json& payload, std::string*) {
            migrationSteps.push_back(1);
            if (!payload.contains("party")) {
                return false;
            }
            auto& section = payload["party"];
            section["coin"] = section.value("gold", 0);
            section.erase("gold");
            return true;
        },
        &error));
    CHECK(upgrader.RegisterMigration(
        2, 3,
        [&](nlohmann::json& payload, std::string*) {
            migrationSteps.push_back(2);
            auto& questSection = payload["quest"];
            questSection["progress"] = questSection.value("progress", 0) + 1000;
            return true;
        },
        &error));
    // 重复登记拒绝。
    CHECK(!upgrader.RegisterMigration(1, 2, [](nlohmann::json&, std::string*) { return true; }, &error));

    int storedVersion = 0;
    error.clear();
    CHECK(upgrader.Load(1, &storedVersion, &error));
    CHECK_INT_EQ(storedVersion, 1); // 交给 fragment 的是档内原始版本
    CHECK_INT_EQ(migrationSteps.size(), 2);
    CHECK_INT_EQ(migrationSteps[0], 1);
    CHECK_INT_EQ(migrationSteps[1], 2);
    CHECK_INT_EQ(newParty.coin, 777);
    CHECK_STR_EQ(newParty.leader, "Elly");
    CHECK_INT_EQ(newParty.restoredFrom, 1);
    CHECK_INT_EQ(newParty.restoreCalls, 1);
    CHECK_INT_EQ(newQuest.progress, 1009);
    CHECK_INT_EQ(newQuest.restoreCalls, 1);

    // 来自更新版本的档：目标版本低于档内版本 → 拒绝。
    jrpg::SaveManager v3Writer(3);
    v3Writer.SetDirectory(oldDir);
    PartyReader v3Party;
    QuestFragment v3Quest;
    CHECK(v3Writer.RegisterFragment(v3Party, &error));
    CHECK(v3Writer.RegisterFragment(v3Quest, &error));
    CHECK(v3Writer.Save(2, "2.0.0", &error));
    jrpg::SaveManager oldReader(1);
    oldReader.SetDirectory(oldDir);
    error.clear();
    CHECK(!oldReader.Load(2, nullptr, &error));
    CHECK(error.find("更新版本") != std::string::npos);

    // 清理临时目录。
    std::filesystem::remove_all(root, ec);
}
