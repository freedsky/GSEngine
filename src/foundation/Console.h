#pragma once

// ---- 控制台（M5.3）----------------------------------------------------------
//
// 一台开发期命令行：把"改个数字要重编译"变成"输一条命令"。它不认识渲染、
// 不认识窗口、不认识 SDL——只做四件事：
//
//   1. 命令注册表（名字 → 回调）
//   2. 一行文本 → 分词 → 分发（带引号支持）
//   3. 输入行编辑（退格按 UTF-8 码位、上下翻历史、Tab 补全）
//   4. 输出缓冲（环形裁剪，渲染层只读它）
//
// 这个文件里**没有一行绘制代码**——绘制在 ConsoleRenderer（F5-07），
// 事件门闸在 Application。分开的收益是：分词、历史、补全、错误提示
// 全都能在没有窗口的测试里跑（见 tests/foundation/ConsoleTests.cpp）。
//
// 用法：
//
//     eva::Console console;
//     console.Register("tp", "tp <x> <y>  传送玩家", [](eva::Console& c, auto& args) {
//         if (args.size() < 2) { c.Print("用法: tp <x> <y>"); return; }
//         ...
//     });
//     console.Execute("tp 100 80");
//
// 命令回调签名偏离了计划文档（计划写 `void(const std::vector<std::string>&)`）：
// 没有 Console& 就没法 Print 结果——`help`、`stats` 这类命令的输出只能靠全局变量，
// 那比多传一个参数糟得多。args **不含命令名**（args[0] 是第一个参数）。

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Types.h"

namespace eva {

class Event;

// ---- 分词 -------------------------------------------------------------------
// 按空白切分；双引号内的空白不切（`say "hello world"` → ["say", "hello world"]）。
// 支持不成对的引号（按"到行尾"处理）——控制台不该因为少打一个引号就拒绝执行。
// 连续空白只产生一个分隔，不产生空参数。
[[nodiscard]] std::vector<std::string> TokenizeCommand(std::string_view line);

// ---- 数字解析 ---------------------------------------------------------------
// 整串必须都能解析（"12abc" 算失败），失败时不修改输出参数。
// 用 std::from_chars 而不是 atoi/strtod：后者静默返回 0，会把"打错字"
// 变成"传送到原点"，是最难查的一类调试事故。
[[nodiscard]] bool ParseInt(std::string_view text, int* out);
[[nodiscard]] bool ParseFloat(std::string_view text, float* out);

class Console {
public:
    // 回调可以打印结果、可以调 Execute 再执行别的命令。
    using CommandFn = std::function<void(Console& console, const std::vector<std::string>& args)>;

    static constexpr usize kMaxOutputLines = 128; // 超出从最旧的丢
    static constexpr usize kMaxHistory = 64;

    Console();

    Console(const Console&) = delete;
    Console& operator=(const Console&) = delete;

    // ---- 命令 ----
    // 重名会覆盖旧命令并告警（脚本里重新注册是常见需求，不该报错）。
    void Register(std::string name, std::string help, CommandFn fn);

    [[nodiscard]] bool HasCommand(std::string_view name) const;

    // 按名字排序的命令列表（help 的显示顺序只取决于名字，便于肉眼查找）。
    [[nodiscard]] std::vector<std::string> CommandNames() const;

    // command 为空时列出全部命令；否则给出单条帮助。
    [[nodiscard]] std::string HelpText(std::string_view command = {}) const;

    // 执行一行。空行/纯空白是空操作（返回 true）。
    // 未知命令 → 打印错误并返回 false（不抛异常，控制台不该中断游戏）。
    bool Execute(std::string_view line);

    // ---- 输出 ----
    void Print(std::string line);
    [[nodiscard]] const std::vector<std::string>& OutputLines() const noexcept { return m_Output; }
    void ClearOutput();

    // ---- 输入行 ----
    [[nodiscard]] const std::string& Input() const noexcept { return m_Input; }
    void SetInput(std::string text);
    void Backspace(); // 删一个 **码位**（中文一个字 3 字节，不能按字节删）
    void Submit();    // 回车：执行当前输入并清空

    // ---- 历史 ----
    // Up = 更旧的一条；Down = 更新的；走到最新之后再 Down 回到"正在编辑的草稿"。
    void HistoryUp();
    void HistoryDown();
    [[nodiscard]] const std::vector<std::string>& History() const noexcept { return m_History; }

    // ---- 开关 ----
    [[nodiscard]] bool IsOpen() const noexcept { return m_Open; }
    void SetOpen(bool open);
    void Toggle();

    // ---- 事件 ----
    // 返回 true 表示事件已被消费，调用方不要再分发给游戏层。
    // 关闭时一律返回 false（不吞任何输入）。
    //
    // 处理：TextInput 追加、Backspace 删字、Enter 提交、Up/Down 翻历史、
    //       Tab 补全、Escape 关闭。其余事件（含鼠标）不消费但同样不放行——
    //       打开状态下由 Application 统一拦截，见 .cpp 的说明。
    bool HandleEvent(const Event& event);

    // 光标闪烁相位：约 1.6Hz 方波，返回 1.0 或 0.25。
    // 不取 0——全灭的那半秒会让人以为光标丢了。
    [[nodiscard]] float CursorAlpha(float timeSeconds) const;

private:
    struct Command {
        std::string name;
        std::string help;
        CommandFn fn;
    };

    // 补全：唯一前缀匹配时补全命令名 + 空格；多个候选时打印候选列表。
    void Complete();

    [[nodiscard]] const Command* Find(std::string_view name) const;

    std::vector<Command> m_Commands;
    std::vector<std::string> m_Output;
    std::vector<std::string> m_History;

    std::string m_Input;
    // 浏览历史的位置：等于 m_History.size() 表示"不在历史里，正在编辑新行"。
    usize m_HistoryCursor = 0;
    // 开始翻历史前正在输入的内容：翻回最新时要还原它，否则用户打的字凭空消失。
    std::string m_HistoryDraft;

    bool m_Open = false;
};

} // namespace eva
