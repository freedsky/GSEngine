#include "framework/data/DataTable.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <limits>
#include <utility>

#include "core/Log.h"
#include "platform/FileSystem.h"

namespace eva {
namespace {

using Json = nlohmann::json;

// 定位串：有 id 用 "items.json#potion"，没 id 用 "items.json 第 3 条"。
// 不用文件行号——JSON 解析器只给字节偏移，"第几行"硬凑出来会骗人（见头文件）。
std::string WhereOf(const std::string& tableName, std::size_t index, std::string_view id) {
    if (!id.empty()) {
        return std::format("{}#{}", tableName, id);
    }
    return std::format("{} 第 {} 条", tableName, index);
}

// 只用于把问题写清楚：说"实际是字符串"，比说"类型不对"少一轮来回。
const char* TypeName(const Json& value) {
    if (value.is_null()) return "null";
    if (value.is_boolean()) return "布尔";
    if (value.is_number_integer() || value.is_number_unsigned()) return "整数";
    if (value.is_number_float()) return "浮点数";
    if (value.is_string()) return "字符串";
    if (value.is_array()) return "数组";
    if (value.is_object()) return "对象";
    return "未知类型";
}

} // namespace

// ---- DataTable ---------------------------------------------------------------

bool DataTable::Load(std::string_view path, std::string_view tableName, std::string* error) {
    Clear();
    m_Name = std::string(tableName);
    m_Path = std::string(path);

    const auto text = FileSystem::ReadText(path);
    if (!text) {
        // ReadText 已记了具体原因（打开失败 / 读失败），这里只补"哪张表"这层上下文。
        const std::string reason = "读取文件失败";
        EVA_LOG_ERROR("数据表 {}（{}）加载失败: {}", m_Name, m_Path, reason);
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    }

    return Parse(*text, error);
}

bool DataTable::LoadFromString(std::string_view text, std::string_view tableName,
                               std::string* error) {
    // 文本版不设置 Path()：没有对应文件，留空比编一个假路径诚实。
    Clear();
    m_Name = std::string(tableName);
    return Parse(text, error);
}

bool DataTable::Parse(std::string_view text, std::string* error) {
    // 失败收口：日志 + 可选 error 输出，统一返回 false（与 SceneSerializer 同一套写法）。
    const auto fail = [this, error](std::string reason) {
        EVA_LOG_ERROR("数据表 {} 加载失败: {}", m_Name, reason);
        if (error != nullptr) {
            *error = std::move(reason);
        }
        return false;
    };

    // allow_exceptions = false：语法错返回 discarded 值，不抛异常（工程约定）。
    // 这里必须留可变版本：下面的行要 std::move 出去，避免整份表再深拷贝一遍。
    Json root = Json::parse(std::string(text), nullptr, false);
    if (root.is_discarded()) {
        return fail("JSON 语法错误");
    }
    if (!root.is_object()) {
        return fail("根节点不是对象（应为 { \"version\", \"rows\" }）");
    }

    // 版本先校验：不认识的版本一律拒绝，绝不"猜字段"——字段含义可能已经变了，
    // 猜出来的数据比加载失败更难查（SceneSerializer 的同一条理由）。
    const auto versionIt = root.find("version");
    if (versionIt == root.end() || !versionIt->is_number_integer()) {
        return fail("缺少整数 \"version\" 字段");
    }
    const auto version = versionIt->get<std::int64_t>();
    if (version != kVersion) {
        return fail(std::format("不认识的表版本 {}（本引擎只认 {}）", version, kVersion));
    }

    const auto rowsIt = root.find("rows");
    if (rowsIt == root.end() || !rowsIt->is_array()) {
        return fail("缺少 \"rows\" 数组");
    }
    if (rowsIt->empty()) {
        // 空表是合法的（还没写内容），但要留一行日志，免得"表没被读到"和"表本来就是空的"混淆。
        EVA_LOG_WARN("数据表 {}: rows 是空数组（编辑器还没填内容？）", m_Name);
        return true;
    }

    std::size_t index = 0;
    for (auto& item : *rowsIt) {
        ++index;

        // 行级问题一律"跳过该行 + Warning"，不影响 Load 的返回值：
        // 一行坏数据不该让整张表不可用（设计稿第 5 节）。
        if (!item.is_object()) {
            ++m_Skipped;
            AddIssue(Level::Warning, WhereOf(m_Name, index, {}),
                     std::format("该行是{}，不是对象，已跳过", TypeName(item)));
            continue;
        }

        const auto idIt = item.find("id");
        if (idIt == item.end() || !idIt->is_string()) {
            ++m_Skipped;
            AddIssue(Level::Warning, WhereOf(m_Name, index, {}), "缺少字符串 \"id\"，已跳过");
            continue;
        }
        std::string id = idIt->get<std::string>();
        if (id.empty()) {
            ++m_Skipped;
            AddIssue(Level::Warning, WhereOf(m_Name, index, {}), "\"id\" 为空，已跳过");
            continue;
        }
        if (Get(id) != nullptr) {
            ++m_Skipped;
            AddIssue(Level::Warning, WhereOf(m_Name, index, id),
                     "id 重复（保留第一条），本行已跳过");
            continue;
        }

        // 行整体 move 进表：root 是临时对象，行要活到下次 Load，复制一遍纯属浪费。
        m_Rows.push_back(Row{std::move(id), std::move(item), static_cast<int>(index)});
    }

    EVA_LOG_INFO("数据表 {}: {} 行，跳过 {} 行，问题 {} 条", m_Name, m_Rows.size(), m_Skipped,
                 m_Issues.size());
    return true;
}

void DataTable::Clear() {
    m_Rows.clear();
    m_Issues.clear();
    m_Name.clear();
    m_Path.clear();
    m_Skipped = 0;
}

const DataTable::Row* DataTable::Get(std::string_view id) const noexcept {
    // 字符串比较而不是哈希：行数两位数，线性扫比维护索引少一处可能不同步的状态。
    for (const auto& row : m_Rows) {
        if (std::string_view{row.id} == id) {
            return &row;
        }
    }
    return nullptr;
}

void DataTable::AddIssue(Level level, std::string where, std::string message) {
    m_Issues.push_back(Issue{level, std::move(where), std::move(message)});
}

// ---- RowReader ---------------------------------------------------------------

RowReader::RowReader(const Json& row, std::string where, std::vector<DataTable::Issue>& issues)
    : m_Row(&row), m_Where(std::move(where)), m_Issues(&issues) {}

const Json* RowReader::Raw(std::string_view key) {
    // 调用方保证 m_Row 指向对象（行不是对象时已在 DataTable::Load 里被跳过）。
    if (m_Row == nullptr) {
        return nullptr;
    }
    // nlohmann 的 find 要 std::string：这里每次构造一次临时串，只发生在加载期，可接受。
    const auto it = m_Row->find(std::string(key));
    if (it == m_Row->end() || it->is_null()) {
        return nullptr; // 可选字段没写：不报告，由调用方决定默认值
    }
    // 记进"已读集合"，供 CheckUnusedKeys 反查拼错的字段名。
    m_Accessed.emplace_back(key);
    return &*it;
}

void RowReader::MarkAccessed(std::string_view key) { m_Accessed.emplace_back(key); }

void RowReader::CheckUnusedKeys() {
    if (m_Row == nullptr) {
        return;
    }
    for (auto it = m_Row->begin(); it != m_Row->end(); ++it) {
        const bool read = std::any_of(m_Accessed.begin(), m_Accessed.end(),
                                      [&it](const std::string& key) { return key == it.key(); });
        if (!read) {
            Report(DataTable::Level::Warning,
                   std::format("未知字段 \"{}\"（拼错了，还是当前版本不认识？）", it.key()));
        }
    }
}

void RowReader::Report(DataTable::Level level, std::string message) {
    m_Issues->push_back(DataTable::Issue{level, m_Where, std::move(message)});
}

int RowReader::Int(std::string_view key, int fallback) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        return fallback; // 可选字段缺省：静默取默认值（见头文件"缺字段的策略"）
    }

    // 只认整数字面量：`"30"` 与 `30.5` 都算类型错（头文件"类型规则"）。
    // 超范围也按类型错报，因为夹到边界会产生一个"看起来正常"的错值。
    //
    // 先判 unsigned 再判 integer：nlohmann 的 is_number_integer() 对 unsigned 也返回 true，
    // 顺序反了会让"超大无符号数"走到 get<int64_t>() 上抛 out_of_range——引擎内不许抛。
    constexpr auto kMin = static_cast<std::int64_t>(std::numeric_limits<int>::min());
    constexpr auto kMax = static_cast<std::int64_t>(std::numeric_limits<int>::max());
    if (value->is_number_unsigned()) {
        const auto number = value->get<std::uint64_t>();
        if (number <= static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            return static_cast<int>(number);
        }
    } else if (value->is_number_integer()) {
        const auto number = value->get<std::int64_t>();
        if (number >= kMin && number <= kMax) {
            return static_cast<int>(number);
        }
    }

    Report(DataTable::Level::Warning,
           std::format("\"{}\" 应为 32 位整数，实际 {}，按默认 {} 处理", key, TypeName(*value),
                       fallback));
    return fallback;
}

float RowReader::Float(std::string_view key, float fallback) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        return fallback;
    }
    if (value->is_number()) {
        return value->get<float>();
    }
    Report(DataTable::Level::Warning,
           std::format("\"{}\" 应为数字，实际 {}，按默认 {} 处理", key, TypeName(*value), fallback));
    return fallback;
}

bool RowReader::Bool(std::string_view key, bool fallback) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        return fallback;
    }
    if (value->is_boolean()) {
        return value->get<bool>();
    }
    Report(DataTable::Level::Warning,
           std::format("\"{}\" 应为 true/false，实际 {}，按默认 {} 处理", key, TypeName(*value),
                       fallback ? "true" : "false"));
    return fallback;
}

std::string RowReader::String(std::string_view key, std::string fallback) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        return fallback;
    }
    if (value->is_string()) {
        return value->get<std::string>();
    }
    Report(DataTable::Level::Warning,
           std::format("\"{}\" 应为字符串，实际 {}，按默认 \"{}\" 处理", key, TypeName(*value),
                       fallback));
    return fallback;
}

std::string RowReader::Enum(std::string_view key, std::string fallback,
                            std::initializer_list<std::string_view> allowed) {
    return Enum(key, std::move(fallback), std::span<const std::string_view>{allowed.begin(),
                                                                           allowed.size()});
}

std::string RowReader::Enum(std::string_view key, std::string fallback,
                            std::span<const std::string_view> allowed) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        return fallback; // 没写就用默认枚举，不报告
    }
    if (!value->is_string()) {
        Report(DataTable::Level::Warning,
               std::format("\"{}\" 应为字符串枚举，实际 {}，按默认 \"{}\" 处理", key, TypeName(*value),
                           fallback));
        return fallback;
    }

    const auto text = value->get<std::string>();
    for (const auto candidate : allowed) {
        if (text == candidate) {
            return text;
        }
    }

    // 把白名单原样列出来：报错信息里直接给出"可以填什么"，省得去翻文档。
    std::string options;
    for (const auto candidate : allowed) {
        if (!options.empty()) {
            options += " / ";
        }
        options += candidate;
    }
    Report(DataTable::Level::Warning,
           std::format("\"{}\" 的值 \"{}\" 不在白名单里（{}），按默认 \"{}\" 处理", key, text, options,
                       fallback));
    return fallback;
}

const Json* RowReader::Object(std::string_view key) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        // 可选字段缺了不吭声：调用方若当真需要，应该用 RequireObject。
        return nullptr;
    }
    if (!value->is_object()) {
        Report(DataTable::Level::Warning,
               std::format("\"{}\" 应为对象，实际 {}", key, TypeName(*value)));
        return nullptr;
    }
    return value;
}

const Json* RowReader::Array(std::string_view key) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        return nullptr;
    }
    if (!value->is_array()) {
        Report(DataTable::Level::Warning,
               std::format("\"{}\" 应为数组，实际 {}", key, TypeName(*value)));
        return nullptr;
    }
    return value;
}

// 必填四件套：缺失/null 与类型不符都记 Error，调用方据此跳过整行。
// 与上面那些"给默认值继续跑"的分界见头文件。

bool RowReader::RequireInt(std::string_view key, int& out) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        Report(DataTable::Level::Error, std::format("缺少必填字段 \"{}\"", key));
        return false;
    }

    // 顺序与 Int 一致：unsigned 先判，避免超大无符号数走到 get<int64_t>() 抛异常。
    constexpr auto kMin = static_cast<std::int64_t>(std::numeric_limits<int>::min());
    constexpr auto kMax = static_cast<std::int64_t>(std::numeric_limits<int>::max());
    if (value->is_number_unsigned()) {
        const auto number = value->get<std::uint64_t>();
        if (number <= static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            out = static_cast<int>(number);
            return true;
        }
    } else if (value->is_number_integer()) {
        const auto number = value->get<std::int64_t>();
        if (number >= kMin && number <= kMax) {
            out = static_cast<int>(number);
            return true;
        }
    }

    Report(DataTable::Level::Error,
           std::format("必填字段 \"{}\" 应为 32 位整数，实际 {}", key, TypeName(*value)));
    return false;
}

bool RowReader::RequireFloat(std::string_view key, float& out) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        Report(DataTable::Level::Error, std::format("缺少必填字段 \"{}\"", key));
        return false;
    }
    if (value->is_number()) {
        out = value->get<float>();
        return true;
    }
    Report(DataTable::Level::Error,
           std::format("必填字段 \"{}\" 应为数字，实际 {}", key, TypeName(*value)));
    return false;
}

bool RowReader::RequireString(std::string_view key, std::string& out) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        Report(DataTable::Level::Error, std::format("缺少必填字段 \"{}\"", key));
        return false;
    }
    if (!value->is_string()) {
        Report(DataTable::Level::Error,
               std::format("必填字段 \"{}\" 应为字符串，实际 {}", key, TypeName(*value)));
        return false;
    }
    out = value->get<std::string>();
    return true;
}

bool RowReader::RequireObject(std::string_view key, const Json*& out) {
    const Json* value = Raw(key);
    if (value == nullptr) {
        Report(DataTable::Level::Error, std::format("缺少必填字段 \"{}\"", key));
        return false;
    }
    if (!value->is_object()) {
        Report(DataTable::Level::Error,
               std::format("必填字段 \"{}\" 应为对象，实际 {}", key, TypeName(*value)));
        return false;
    }
    out = value;
    return true;
}

} // namespace eva
