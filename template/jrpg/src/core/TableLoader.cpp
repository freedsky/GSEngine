#include "core/TableLoader.h"

#include <optional>
#include <set>
#include <utility>

#include "platform/FileSystem.h"

namespace jrpg {
namespace {

void AddIssue(std::vector<TableIssue>& issues, IssueLevel level, std::string where,
              std::string message) {
    issues.push_back(TableIssue{level, std::move(where), std::move(message)});
}

bool MatchesType(const nlohmann::json& value, FieldType type) {
    switch (type) {
    case FieldType::Any:
        return true;
    case FieldType::String:
        return value.is_string();
    case FieldType::Integer:
        return value.is_number_integer();
    case FieldType::Number:
        return value.is_number();
    case FieldType::Boolean:
        return value.is_boolean();
    case FieldType::Object:
        return value.is_object();
    case FieldType::Array:
        return value.is_array();
    }
    return false;
}

const char* FieldTypeName(FieldType type) noexcept {
    switch (type) {
    case FieldType::Any:
        return "any";
    case FieldType::String:
        return "string";
    case FieldType::Integer:
        return "integer";
    case FieldType::Number:
        return "number";
    case FieldType::Boolean:
        return "boolean";
    case FieldType::Object:
        return "object";
    case FieldType::Array:
        return "array";
    }
    return "unknown";
}

bool IsAllowedEnum(const std::string& value, const std::vector<std::string>& allowed) {
    for (const std::string& candidate : allowed) {
        if (candidate == value) {
            return true;
        }
    }
    return false;
}

std::string EnumListText(const std::vector<std::string>& allowed) {
    std::string text;
    for (const std::string& candidate : allowed) {
        if (!text.empty()) {
            text += "|";
        }
        text += candidate;
    }
    return text;
}

} // namespace

void Table::Clear() {
    m_Rows.clear();
    m_SkippedRows = 0;
}

const Table::Row* Table::Find(std::string_view id) const noexcept {
    for (const Row& row : m_Rows) {
        if (row.id == id) {
            return &row;
        }
    }
    return nullptr;
}

bool TableLoader::LoadFromString(std::string_view text, const TableSchema& schema, Table& out,
                                 std::vector<TableIssue>& issues) {
    out.Clear();
    out.m_Schema = schema;
    issues.clear();

    const std::string tableName = schema.name.empty() ? std::string("table") : schema.name;
    const std::string prefix = tableName + ".json";

    nlohmann::json root = nlohmann::json::parse(text.begin(), text.end(), nullptr, false);
    if (root.is_discarded()) {
        AddIssue(issues, IssueLevel::Error, prefix, "JSON 解析失败（语法错误）");
        return false;
    }
    if (!root.is_object()) {
        AddIssue(issues, IssueLevel::Error, prefix, "表顶层必须是 JSON 对象");
        return false;
    }

    const auto versionIt = root.find("version");
    if (versionIt == root.end() || !versionIt->is_number_integer()) {
        AddIssue(issues, IssueLevel::Error, prefix, "缺少整数字段 version");
        return false;
    }
    const int version = versionIt->get<int>();
    if (version != schema.version) {
        AddIssue(issues, IssueLevel::Error, prefix,
                 "version=" + std::to_string(version) + " 与 schema.version=" +
                     std::to_string(schema.version) + " 不一致");
        return false;
    }

    const auto rowsIt = root.find("rows");
    if (rowsIt == root.end() || !rowsIt->is_array()) {
        AddIssue(issues, IssueLevel::Error, prefix, "缺少数组字段 rows");
        return false;
    }

    std::set<std::string> seenIds;
    std::size_t rowIndex = 0;
    for (const nlohmann::json& raw : *rowsIt) {
        const std::string fallbackWhere = prefix + "#" + std::to_string(rowIndex);
        auto skipRow = [&](std::string where, std::string message) {
            AddIssue(issues, IssueLevel::Error, std::move(where), std::move(message));
            ++out.m_SkippedRows;
        };

        if (!raw.is_object()) {
            skipRow(fallbackWhere, "行必须是 JSON 对象");
            ++rowIndex;
            continue;
        }

        const auto idIt = raw.find("id");
        if (idIt == raw.end() || !idIt->is_string() || idIt->get_ref<const std::string&>().empty()) {
            skipRow(fallbackWhere, "缺少非空字符串字段 id");
            ++rowIndex;
            continue;
        }
        const std::string id = idIt->get<std::string>();
        const std::string where = prefix + "#" + id;

        if (!seenIds.insert(id).second) {
            skipRow(where, "id 重复: " + id);
            ++rowIndex;
            continue;
        }

        bool valid = true;
        for (const ColumnRule& column : schema.columns) {
            const auto valueIt = raw.find(column.name);
            const bool missing = (valueIt == raw.end()) || valueIt->is_null();
            if (missing) {
                if (column.required) {
                    AddIssue(issues, IssueLevel::Error, where,
                             "缺少必填列: " + column.name);
                    valid = false;
                }
                continue;
            }
            if (!MatchesType(*valueIt, column.type)) {
                AddIssue(issues, IssueLevel::Error, where,
                         "列 " + column.name + " 类型应为 " + FieldTypeName(column.type));
                valid = false;
                continue;
            }
            if (!column.enumValues.empty()) {
                if (!valueIt->is_string() ||
                    !IsAllowedEnum(valueIt->get_ref<const std::string&>(), column.enumValues)) {
                    AddIssue(issues, IssueLevel::Error, where,
                             "列 " + column.name + " 取值不在白名单 {" +
                                 EnumListText(column.enumValues) + "}");
                    valid = false;
                }
            }
        }

        if (valid && schema.rejectUnknownKeys) {
            for (const auto& [key, value] : raw.items()) {
                (void)value;
                if (key == "id") {
                    continue;
                }
                bool declared = false;
                for (const ColumnRule& column : schema.columns) {
                    if (column.name == key) {
                        declared = true;
                        break;
                    }
                }
                if (!declared) {
                    AddIssue(issues, IssueLevel::Error, where,
                             "出现 schema 未声明的列: " + key);
                    valid = false;
                }
            }
        }

        if (valid) {
            Table::Row row;
            row.id = id;
            row.index = rowIndex;
            row.data = raw;
            out.m_Rows.push_back(std::move(row));
        } else {
            ++out.m_SkippedRows;
        }
        ++rowIndex;
    }

    if (out.m_SkippedRows > 0) {
        AddIssue(issues, IssueLevel::Warning, prefix,
                 "共跳过 " + std::to_string(out.m_SkippedRows) + " 行（详见上方错误）");
    }
    return true;
}

bool TableLoader::LoadFromFile(std::string_view path, const TableSchema& schema, Table& out,
                               std::vector<TableIssue>& issues) {
    out.Clear();
    out.m_Schema = schema;
    issues.clear();

    // 缺文件先判存在：避免用引擎 FileSystem 读不存在文件时打 ERROR 日志（调用方按 issues 判定）。
    if (!gs::FileSystem::Exists(path)) {
        AddIssue(issues, IssueLevel::Error, std::string(path),
                 "表文件不存在: " + std::string(path));
        return false;
    }
    const std::optional<std::string> text = gs::FileSystem::ReadText(path);
    if (!text) {
        AddIssue(issues, IssueLevel::Error, std::string(path),
                 "无法读取表文件: " + std::string(path));
        return false;
    }
    return LoadFromString(*text, schema, out, issues);
}

} // namespace jrpg
