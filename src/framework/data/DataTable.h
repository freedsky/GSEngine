#pragma once

// 通用数据表：一份 JSON 文件 → 一组 { id, 原始行 }。
//
// 边界（重要）：DataTable **不认识任何具体字段**。
//   它只管三件事：读文件、校验外壳（version / rows / id 唯一性）、按 id 取行。
//   "price 该是什么类型""effect 里的动词合不合法"是 GameDatabase 的 schema，不在这里。
//   这条边界是刻意的：M7 换游戏内容时，框架层应该一行都不用改。
//
// 文件外形（与 docs/plan/M6-jrpg.md 的 M6.1 设计稿一致）：
//   { "version": 1, "rows": [ { "id": "potion", "name": "回复药", ... } ] }
//
// 为什么顶层是对象而不是裸数组：
//   ① 版本号是唯一能在"不改代码"的前提下挡住旧格式的杠杆；
//   ② 能区分"空表"（rows 是空数组）与"格式写错"（根本没有 rows）——裸数组两者都是 []。
//
// 错误分级（设计稿第 5 节）：
//   表级：文件读不到 / JSON 语法错 / version 不认识 / rows 不是数组
//         → Load() 返回 false、表保持空、error 写原因；调用方打 ERROR 后继续跑。
//   行级：行不是对象 / 缺 id / id 不是字符串 / id 重复
//         → 跳过该行 + 记一条 Issue(Warning)，**不影响 Load 的返回值**。
//   引用级、字段类型：上层（GameDatabase）的事，问题同样记进这里（AddIssue）。
//
// 定位串为什么不是"文件:行号"：
//   JSON 解析器只给字节偏移，不给"某条数据在文件第几行"，硬凑出来的行号会骗人。
//   所以问题定位用 "items.json#potion"（有 id）或 "items.json 第 3 条"（没 id）——
//   id 比行号更适合人肉定位，也适合粘进 issue。
//
// 字段读取见同文件的 RowReader。

#include <cstddef>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace eva {

class DataTable {
public:
    // 一行。data 保留整行原始 JSON（含 id），需要什么字段由调用方自己取。
    //
    // 为什么不在这里解析成结构体：`db items potion` 要打的就是"文件里写了什么"，
    // 保留原始行省掉"解析后再反向拼回去"这一层翻译；解析成类型化数据是 GameDatabase 的活。
    struct Row {
        std::string id;
        nlohmann::json data;
        int index = 0; // 在 rows 数组里从 1 起的序号，仅用于报错定位（不是文件行号）
    };

    enum class Level {
        Info,    // 提示：不影响使用（如"没有任何道具引用这个法术"）
        Warning, // 已降级处理：跳过该行 / 用了默认值
        Error,   // 必填缺失或引用不存在：保留原始行，但该行数据不可用
    };

    // 一条问题。where 是定位串，message 是一句中文（直接进日志，不再二次加工）。
    struct Issue {
        Level level = Level::Warning;
        std::string where;
        std::string message;
    };

    static constexpr int kVersion = 1;

    // 加载。path 为磁盘路径（由调用方用 AssetPaths 解析，本类不认识资源根）；
    // tableName 只用于日志与定位串（"items" → "items.json#potion"），
    // 两者分开是为了单测能喂临时文件、日志里仍显示正式表名。
    //
    // 返回 false 只代表**表级**失败，此时表为空、error（非 nullptr 时）写入原因。
    // 返回 true 时也可能有 Issue，调用方应把 Issues() 一并汇总打印。
    [[nodiscard]] bool Load(std::string_view path, std::string_view tableName,
                            std::string* error = nullptr);

    // 文本版：单测不落盘用，`Load` 内部也是"读文件 → 走这里"。
    // 失败语义与 Load 相同；不设置 Path()（本来就没有对应文件）。
    [[nodiscard]] bool LoadFromString(std::string_view text, std::string_view tableName,
                                      std::string* error = nullptr);

    void Clear();

    // 按 id 取行。找不到返回 nullptr（**不**记问题：查不到 id 常常是正常分支，
    // 比如"玩家没学这个法术"）。
    //
    // 线性查找：本游戏的表都在两位数行，维护哈希索引反而多一处可能不同步的状态。
    // 行数上千时再加索引，那时才有必要。
    [[nodiscard]] const Row* Get(std::string_view id) const noexcept;

    [[nodiscard]] const std::vector<Row>& Rows() const noexcept { return m_Rows; }
    [[nodiscard]] std::size_t Size() const noexcept { return m_Rows.size(); }
    [[nodiscard]] bool Empty() const noexcept { return m_Rows.empty(); }

    [[nodiscard]] const std::vector<Issue>& Issues() const noexcept { return m_Issues; }
    [[nodiscard]] int SkippedRows() const noexcept { return m_Skipped; }

    // 表名（不带扩展名）与加载路径，日志与 `db` 命令显示用。
    [[nodiscard]] const std::string& Name() const noexcept { return m_Name; }
    [[nodiscard]] const std::string& Path() const noexcept { return m_Path; }

    // 让上层把"自己发现的问题"（schema 校验、交叉引用）记进同一份清单：
    // 启动汇总只有一处来源，不必在上层再拼一个平行的错误列表。
    void AddIssue(Level level, std::string where, std::string message);

private:
    // 真正的解析流程：外壳校验 + 行循环。Load / LoadFromString 只负责准备 m_Name 这一步。
    [[nodiscard]] bool Parse(std::string_view text, std::string* error);

    std::vector<Row> m_Rows;
    std::vector<Issue> m_Issues;
    std::string m_Name;
    std::string m_Path;
    int m_Skipped = 0;
};

// ---- RowReader ---------------------------------------------------------------
// 读一行里的字段：缺字段 / 类型不符 → 用默认值 + 记一条 Warning，不抛不崩（工程约定）。
//
// 为什么做成小对象而不是自由函数：每次读取都要带上"这一行是谁"（定位串）与
// "问题记到哪"（上层的问题清单），两样都是状态；做成对象后调用处就是一行。
//
// 类型规则（宁可严一点，不做隐式转换）：
//   - Int 只认 JSON 整数字面量：`"30"`（字符串）与 `30.5`（浮点）都算类型错；
//   - Float 认整数与浮点；
//   - String 不认数字，Bool 只认 true/false。
// 理由：文件里写错但"正好能跑"，比加载期就报出来危险得多——前者的症状会漂到几百行之外。
//
// 缺字段的策略（2026-11-18 调整，冒烟测试暴露的）：
//   **可选字段缺省时静默取默认值，不报告。** 默认值存在的意义就是"作者可以不写"，
//   每省略一次报一条，真实数据文件会有几百条噪音，把真错误淹掉。
//   代价是"字段名拼错"也会静默——所以补了 CheckUnusedKeys()：解析器读过的键之外
//   还有别的键，就说明要么拼错了、要么写了不认识的字段，那才报警。
class RowReader {
public:
    // issues 由调用方持有（通常是 GameDatabase 的问题清单），本类只往里追加。
    // row 必须是对象；调用方在构造前就该保证（行不是对象时已在 DataTable 里被跳过）。
    RowReader(const nlohmann::json& row, std::string where,
              std::vector<DataTable::Issue>& issues);

    [[nodiscard]] int Int(std::string_view key, int fallback);
    [[nodiscard]] float Float(std::string_view key, float fallback);
    [[nodiscard]] bool Bool(std::string_view key, bool fallback);
    [[nodiscard]] std::string String(std::string_view key, std::string fallback = {});

    // 必填字段：检查 + 类型 + 赋值一次做完。缺失 / null / 类型不符 → 记 Error
    // 并返回 false，调用方据此跳过整行（设计稿"行级：跳过该行"）。
    //
    // 为什么做成"读取"而不是"检查"：几乎每次检查之后都要紧接着再读一遍，
    // 分成两步等于把同一个字段名写两遍——写错其中一处，检查就形同虚设，而且不会报错。
    //
    // 为什么分 Int/Float/String/Object 而不是带类型参数的通用版：调用处一眼看出要求什么；
    // 传一个"类型枚举"写错值时编译器也帮不上忙。
    [[nodiscard]] bool RequireInt(std::string_view key, int& out);
    [[nodiscard]] bool RequireFloat(std::string_view key, float& out);
    [[nodiscard]] bool RequireString(std::string_view key, std::string& out);
    [[nodiscard]] bool RequireObject(std::string_view key, const nlohmann::json*& out);

    // 枚举字段：值必须落在白名单里，否则用 fallback + Warning。
    // 白名单就地传，省得每张表各写一遍 if-else 链（也少一处漏改的机会）。
    [[nodiscard]] std::string Enum(std::string_view key, std::string fallback,
                                   std::initializer_list<std::string_view> allowed);

    // span 版：白名单由常量表驱动时用。有了它，"枚举名"与"枚举值"只需要写一份，
    // 不必在调用处再抄一遍字符串列表（两处同步是迟早会漏的）。
    [[nodiscard]] std::string Enum(std::string_view key, std::string fallback,
                                   std::span<const std::string_view> allowed);

    // 子对象 / 子数组：不存在或类型不符 → nullptr（并记 Warning）。
    // 返回指针而不是 optional<json>：调用处多是"有就读、没有就跳过"，指针最直接。
    [[nodiscard]] const nlohmann::json* Object(std::string_view key);
    [[nodiscard]] const nlohmann::json* Array(std::string_view key);

    // 标记"这个键已经读过了"。只有绕过存取器直接读原始 JSON 的代码才需要手调
    // （例如"字符串或字符串数组"这种兼容读取）。
    void MarkAccessed(std::string_view key);

    // 检查这一行有没有"没人读过的键"。有就报警——这是"可选字段缺省静默"的配套：
    // 少了字段不吭声，但**多出**一个键（拼错名、写了不认识的字段）必须吭声。
    // 解析一行结束前调用一次；嵌套对象各自调各自的。
    void CheckUnusedKeys();

private:
    void Report(DataTable::Level level, std::string message);

    // 取字段：不存在或值为 null → nullptr，不记问题（可选字段缺省是合法的）。
    // 同时把键记进"已读集合"，供 CheckUnusedKeys 反查。
    [[nodiscard]] const nlohmann::json* Raw(std::string_view key);

    const nlohmann::json* m_Row = nullptr;
    std::string m_Where;
    std::vector<DataTable::Issue>* m_Issues = nullptr;
    std::vector<std::string> m_Accessed;
};

} // namespace eva
