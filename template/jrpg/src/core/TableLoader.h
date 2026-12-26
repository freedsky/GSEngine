#pragma once

// 数据表装载器：JSON 文本 → 按框架 schema 校验 → 只读行视图。
//
// 边界（设计 §二.4 / §三）：
//   - 本类不认识任何具体游戏表（items/skills/...），只提供通用的外壳 + 字段校验；
//   - 具体表的 schema（列名/类型/必填/枚举）由框架表定义或项目数据层提供，引擎不参与；
//   - JSON 语法解析复用 SDK 导出的 nlohmann::json；文件读取复用 SDK platform/FileSystem。
//
// 文件外壳：{ "version": <int>, "rows": [ { "id": "<唯一字符串>", ... }, ... ] }
//
// 错误分级：
//   表级（返回 false，out 清空）：
//     文件读不到 / JSON 语法错 / 顶层不是对象 / version 缺失或与 schema.version 不符 /
//     rows 缺失或不是数组；
//   行级（返回 true，但坏行被跳过并记 Error）：
//     行不是对象 / id 缺失或非字符串或重复 / 必填列缺失或为 null / 类型不符 /
//     枚举值不在白名单 / 出现 schema 未声明的键（rejectUnknownKeys=true 时）。
//
// TableIssue.where 形如 "items.json#potion"（有可用 id）或 "items.json#3"（第 3 行，0 起）。

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace jrpg {

enum class FieldType {
    Any = 0,
    String,
    Integer,
    Number,
    Boolean,
    Object,
    Array,
};

struct ColumnRule {
    std::string name;
    FieldType type = FieldType::Any;
    bool required = false;
    // 非空时：字段必须是字符串且取值在白名单内。
    std::vector<std::string> enumValues;
};

struct TableSchema {
    std::string name; // 表名（不带扩展名），用于定位串与日志
    int version = 1;
    std::vector<ColumnRule> columns;
    bool rejectUnknownKeys = true; // 反查 schema 未声明的键（防拼错列名）
};

enum class IssueLevel {
    Warning = 0,
    Error,
};

struct TableIssue {
    IssueLevel level = IssueLevel::Error;
    std::string where;
    std::string message;
};

// 只读表视图：装载成功后数据归 Table 所有；外部拿到 const 引用/指针。
class Table {
public:
    struct Row {
        std::string id;
        std::size_t index = 0; // 在 rows 数组中的 0 起序号
        nlohmann::json data;   // 整行原始 JSON（含 id）
    };

    [[nodiscard]] const Row* Find(std::string_view id) const noexcept;
    [[nodiscard]] const std::vector<Row>& Rows() const noexcept { return m_Rows; }
    [[nodiscard]] std::size_t Size() const noexcept { return m_Rows.size(); }
    [[nodiscard]] bool Empty() const noexcept { return m_Rows.empty(); }
    [[nodiscard]] std::size_t SkippedRows() const noexcept { return m_SkippedRows; }
    [[nodiscard]] const TableSchema& Schema() const noexcept { return m_Schema; }

private:
    friend class TableLoader;
    void Clear();

    TableSchema m_Schema;
    std::vector<Row> m_Rows;
    std::size_t m_SkippedRows = 0;
};

class TableLoader {
public:
    // 会把 out 与 issues 清空后重新填充。
    [[nodiscard]] static bool LoadFromString(std::string_view text, const TableSchema& schema,
                                             Table& out, std::vector<TableIssue>& issues);
    [[nodiscard]] static bool LoadFromFile(std::string_view path, const TableSchema& schema,
                                           Table& out, std::vector<TableIssue>& issues);
};

} // namespace jrpg
