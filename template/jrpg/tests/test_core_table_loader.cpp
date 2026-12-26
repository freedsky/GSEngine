#include "TestHarness.h"
#include "Tests.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/TableLoader.h"

namespace {

jrpg::TableSchema MakeItemSchema() {
    jrpg::TableSchema schema;
    schema.name = "items";
    schema.version = 1;
    schema.columns = {
        {"name", jrpg::FieldType::String, true, {}},
        {"category", jrpg::FieldType::String, true, {"consumable", "weapon"}},
        {"price", jrpg::FieldType::Integer, true, {}},
        {"note", jrpg::FieldType::String, false, {}},
    };
    return schema;
}

std::size_t CountErrors(const std::vector<jrpg::TableIssue>& issues) {
    std::size_t count = 0;
    for (const jrpg::TableIssue& issue : issues) {
        if (issue.level == jrpg::IssueLevel::Error) {
            ++count;
        }
    }
    return count;
}

bool HasErrorAt(const std::vector<jrpg::TableIssue>& issues, const std::string& fragment) {
    for (const jrpg::TableIssue& issue : issues) {
        if (issue.level == jrpg::IssueLevel::Error && issue.where.find(fragment) != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

void RunTableLoaderTests() {
    tests::BeginTest("core/TableLoader");

    const jrpg::TableSchema schema = MakeItemSchema();
    jrpg::Table table;
    std::vector<jrpg::TableIssue> issues;

    // 正常表：两行均可读，未声明列不出现，必填齐全，枚举合法。
    const char* valid = R"JSON({
        "version": 1,
        "rows": [
            {"id": "potion", "name": "回复药", "category": "consumable", "price": 30},
            {"id": "sword", "name": "铁剑", "category": "weapon", "price": 100, "note": "初始装备"}
        ]
    })JSON";
    CHECK(jrpg::TableLoader::LoadFromString(valid, schema, table, issues));
    CHECK(issues.empty());
    CHECK_INT_EQ(table.Size(), 2);
    CHECK_INT_EQ(table.SkippedRows(), 0);
    const jrpg::Table::Row* potion = table.Find("potion");
    CHECK(potion != nullptr);
    if (potion != nullptr) {
        CHECK_STR_EQ(potion->id, "potion");
        CHECK_INT_EQ(potion->index, 0);
        CHECK_STR_EQ(potion->data.at("name").get<std::string>(), "回复药");
        CHECK_INT_EQ(potion->data.at("price").get<int>(), 30);
    }
    const jrpg::Table::Row* sword = table.Find("sword");
    CHECK(sword != nullptr);
    if (sword != nullptr) {
        CHECK_INT_EQ(sword->index, 1);
        CHECK_STR_EQ(sword->data.at("note").get<std::string>(), "初始装备");
    }
    CHECK(table.Find("missing") == nullptr);

    // 表级失败：版本号不符。
    issues.clear();
    const char* wrongVersion = R"JSON({"version": 2, "rows": []})JSON";
    CHECK(!jrpg::TableLoader::LoadFromString(wrongVersion, schema, table, issues));
    CHECK(table.Empty());
    CHECK(CountErrors(issues) >= 1);
    CHECK(HasErrorAt(issues, "items.json"));

    // 表级失败：缺少 version / rows 非数组 / 语法错误 / 顶层非对象。
    CHECK(!jrpg::TableLoader::LoadFromString(R"JSON({"rows": []})JSON", schema, table, issues));
    CHECK(!jrpg::TableLoader::LoadFromString(R"JSON({"version": 1, "rows": {}})JSON", schema, table, issues));
    CHECK(!jrpg::TableLoader::LoadFromString(R"JSON({"version": 1, "rows": [)JSON", schema, table, issues));
    CHECK(!jrpg::TableLoader::LoadFromString(R"JSON([])JSON", schema, table, issues));
    CHECK(table.Empty());
    CHECK(CountErrors(issues) >= 1);

    // 行级失败：全部跳过，但表级返回 true（外壳合法）。
    const char* badRows = R"JSON({
        "version": 1,
        "rows": [
            {"id": "missing_price", "name": "缺价格", "category": "consumable"},
            {"id": "bad_enum", "name": "非法分类", "category": "armor", "price": 1},
            {"id": "bad_type", "name": "价格类型错", "category": "consumable", "price": "30"},
            {"id": "typo", "name": "拼错列", "category": "consumable", "price": 5, "pirce": 9},
            {"id": "dup", "name": "甲", "category": "consumable", "price": 1},
            {"id": "dup", "name": "乙", "category": "weapon", "price": 2},
            {"name": "缺 id", "category": "consumable", "price": 3},
            "not-an-object",
            {"id": "ok", "name": "合法行", "category": "weapon", "price": 9}
        ]
    })JSON";
    CHECK(jrpg::TableLoader::LoadFromString(badRows, schema, table, issues));
    CHECK_INT_EQ(table.Size(), 2); // 第一条 dup（有效）+ 末尾 ok
    CHECK_INT_EQ(table.SkippedRows(), 7);
    CHECK(table.Find("dup") != nullptr);
    CHECK(table.Find("ok") != nullptr);
    CHECK(HasErrorAt(issues, "items.json#missing_price"));
    CHECK(HasErrorAt(issues, "items.json#bad_enum"));
    CHECK(HasErrorAt(issues, "items.json#bad_type"));
    CHECK(HasErrorAt(issues, "items.json#typo"));
    CHECK(HasErrorAt(issues, "items.json#dup"));
    CHECK(HasErrorAt(issues, "items.json#6"));
    CHECK(HasErrorAt(issues, "items.json#7"));
    CHECK(CountErrors(issues) >= 7);

    // rejectUnknownKeys=false 时允许额外键。
    jrpg::TableSchema relaxed = schema;
    relaxed.rejectUnknownKeys = false;
    const char* withExtra = R"JSON({"version": 1, "rows": [
        {"id": "extra", "name": "扩展", "category": "consumable", "price": 1, "future_field": true}
    ]})JSON";
    CHECK(jrpg::TableLoader::LoadFromString(withExtra, relaxed, table, issues));
    CHECK_INT_EQ(table.Size(), 1);
    CHECK(CountErrors(issues) == 0);

    // LoadFromFile：写临时 UTF-8 文件读取；缺文件返回 false。
    const std::filesystem::path filePath =
        std::filesystem::temp_directory_path() / "gsjrpg_table_loader_test.json";
    {
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        out << valid;
    }
    const std::u8string utf8 = filePath.u8string();
    const std::string utf8Path(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    CHECK(jrpg::TableLoader::LoadFromFile(utf8Path, schema, table, issues));
    CHECK_INT_EQ(table.Size(), 2);
    CHECK(CountErrors(issues) == 0);
    std::error_code ec;
    std::filesystem::remove(filePath, ec);

    issues.clear();
    CHECK(!jrpg::TableLoader::LoadFromFile(utf8Path, schema, table, issues));
    CHECK(table.Empty());
    CHECK(CountErrors(issues) >= 1);
}
