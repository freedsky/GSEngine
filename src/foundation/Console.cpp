#include "foundation/Console.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <system_error>

#include "core/Event.h"
#include "core/Log.h"

namespace eva {
namespace {

bool IsBlank(char c) noexcept {
    return c == ' ' || c == '\t';
}

// 从尾部删掉一个完整 UTF-8 码位。
// 中文一个字 3 字节；按字节退格会留下半截序列，渲染出来是"乱码方块"。
// 做法：先删所有续字节（10xxxxxx），再删起始字节。
void PopCodepoint(std::string& text) noexcept {
    while (!text.empty()) {
        const char last = text.back();
        text.pop_back();
        if ((static_cast<unsigned char>(last) & 0xC0) != 0x80) {
            break; // 删到起始字节（含 ASCII）就停
        }
    }
}

} // namespace

std::vector<std::string> TokenizeCommand(std::string_view line) {
    std::vector<std::string> tokens;
    std::string current;
    bool inQuotes = false;
    // 区分"当前参数是空的"和"当前还没开始收集"：
    // `say ""` 要产生一个空参数，而连续空白不能产生空参数。
    bool collecting = false;

    for (const char c : line) {
        if (inQuotes) {
            if (c == '"') {
                inQuotes = false;
            } else {
                current.push_back(c);
            }
            continue;
        }

        if (c == '"') {
            inQuotes = true;
            collecting = true;
            continue;
        }

        if (IsBlank(c)) {
            if (collecting) {
                tokens.push_back(current);
                current.clear();
                collecting = false;
            }
            continue;
        }

        current.push_back(c);
        collecting = true;
    }

    if (collecting) {
        tokens.push_back(current); // 引号没闭合也照收：控制台不该因为少个引号拒绝执行
    }
    return tokens;
}

bool ParseInt(std::string_view text, int* out) {
    if (text.empty()) {
        return false;
    }
    int value = 0;
    const char* const begin = text.data();
    const char* const end = begin + text.size();
    const auto result = std::from_chars(begin, end, value);
    // 必须整串都吃进去："12abc" 算失败，而不是静默取 12
    if (result.ec != std::errc{} || result.ptr != end) {
        return false;
    }
    if (out != nullptr) {
        *out = value;
    }
    return true;
}

bool ParseFloat(std::string_view text, float* out) {
    if (text.empty()) {
        return false;
    }
    float value = 0.0f;
    const char* const begin = text.data();
    const char* const end = begin + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return false;
    }
    if (out != nullptr) {
        *out = value;
    }
    return true;
}

Console::Console() {
    // 内建命令随对象一起就位：`help` 依赖命令表，别的地方复制不出来。
    Register("help", "help [cmd]   列出全部命令 / 查看单条用法",
             [](Console& console, const std::vector<std::string>& args) {
                 console.Print(console.HelpText(args.empty() ? std::string_view{} : args[0]));
             });

    Register("clear", "clear   清空输出",
             [](Console& console, const std::vector<std::string>&) { console.ClearOutput(); });
}

void Console::Register(std::string name, std::string help, CommandFn fn) {
    if (name.empty() || !fn) {
        EVA_LOG_WARN("Console: 注册命令被忽略（名字为空或回调为空）");
        return;
    }

    for (Command& existing : m_Commands) {
        if (existing.name == name) {
            // 重名覆盖而不是报错：脚本/调试面板重复注册是常见需求。
            EVA_LOG_WARN("Console: 命令 '{}' 被重新注册，旧实现被替换", name);
            existing.help = std::move(help);
            existing.fn = std::move(fn);
            return;
        }
    }
    m_Commands.push_back(Command{std::move(name), std::move(help), std::move(fn)});
}

const Console::Command* Console::Find(std::string_view name) const {
    for (const Command& command : m_Commands) {
        if (command.name == name) {
            return &command;
        }
    }
    return nullptr;
}

bool Console::HasCommand(std::string_view name) const {
    return Find(name) != nullptr;
}

std::vector<std::string> Console::CommandNames() const {
    std::vector<std::string> names;
    names.reserve(m_Commands.size());
    for (const Command& command : m_Commands) {
        names.push_back(command.name);
    }
    // 按名字排序：help 的顺序不该取决于注册顺序
    std::sort(names.begin(), names.end());
    return names;
}

std::string Console::HelpText(std::string_view command) const {
    if (!command.empty()) {
        const Command* found = Find(command);
        if (found == nullptr) {
            return std::format("未知命令: {}（help 查看全部）", command);
        }
        return std::format("{}  —  {}", found->name, found->help);
    }

    const std::vector<std::string> names = CommandNames();
    std::string text = std::format("命令 {} 个（help <cmd> 看单条）：", names.size());
    for (const std::string& name : names) {
        const Command* found = Find(name);
        text += std::format("\n  {:<8} {}", name, (found != nullptr) ? found->help : "");
    }
    return text;
}

bool Console::Execute(std::string_view line) {
    const std::vector<std::string> tokens = TokenizeCommand(line);
    if (tokens.empty()) {
        return true; // 空行是合法的空操作
    }

    const Command* command = Find(tokens[0]);
    if (command == nullptr) {
        Print(std::format("未知命令: {}（help 查看全部）", tokens[0]));
        return false;
    }

    // args[0] = 第一个参数，不含命令名
    const std::vector<std::string> args(tokens.begin() + 1, tokens.end());
    command->fn(*this, args);
    return true;
}

void Console::Print(std::string line) {
    // 允许一次打印多行（help 的输出）：按 '\n' 拆成独立行，
    // 渲染层只管一行一行画，不用处理换行。
    usize start = 0;
    for (;;) {
        const usize end = line.find('\n', start);
        if (end == std::string::npos) {
            m_Output.push_back(line.substr(start));
        } else {
            m_Output.push_back(line.substr(start, end - start));
        }

        if (m_Output.size() > kMaxOutputLines) {
            m_Output.erase(m_Output.begin()); // 超出从最旧的丢
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
}

void Console::ClearOutput() {
    m_Output.clear();
}

void Console::SetInput(std::string text) {
    m_Input = std::move(text);
    // 手动改输入 = 退出历史浏览状态，否则下次上翻会跳到奇怪的位置
    m_HistoryCursor = m_History.size();
    m_HistoryDraft.clear();
}

void Console::Backspace() {
    PopCodepoint(m_Input);
}

void Console::Submit() {
    const std::string line = m_Input;
    m_Input.clear();
    m_HistoryCursor = m_History.size();
    m_HistoryDraft.clear();

    if (TokenizeCommand(line).empty()) {
        return; // 空行不入历史
    }

    // 连续重复的命令不重复入历史：按住回车不该把历史刷满同一条。
    if (m_History.empty() || m_History.back() != line) {
        m_History.push_back(line);
        if (m_History.size() > kMaxHistory) {
            m_History.erase(m_History.begin());
        }
    }

    Print("> " + line);
    (void)Execute(line); // 失败信息由 Execute 自己打印
}

void Console::HistoryUp() {
    if (m_History.empty()) {
        return;
    }
    // 第一次上翻时记住正在编辑的内容，翻回来要还原
    if (m_HistoryCursor == m_History.size()) {
        m_HistoryDraft = m_Input;
    }
    if (m_HistoryCursor > 0) {
        --m_HistoryCursor;
    }
    m_Input = m_History[m_HistoryCursor];
}

void Console::HistoryDown() {
    if (m_HistoryCursor >= m_History.size()) {
        return;
    }
    ++m_HistoryCursor;
    m_Input = (m_HistoryCursor == m_History.size()) ? m_HistoryDraft : m_History[m_HistoryCursor];
}

void Console::Complete() {
    // 只补命令名（第一个词）。已经在打参数时 Tab 没有意义——
    // 参数补全需要每个命令自己提供候选，M5 不做。
    if (m_Input.find(' ') != std::string::npos) {
        return;
    }

    std::vector<std::string> matches;
    for (const Command& command : m_Commands) {
        if (command.name.rfind(m_Input, 0) == 0) { // 前缀匹配
            matches.push_back(command.name);
        }
    }
    std::sort(matches.begin(), matches.end());

    if (matches.empty()) {
        Print(std::format("无匹配: {}*", m_Input));
        return;
    }
    if (matches.size() == 1) {
        m_Input = matches[0] + " "; // 补全后带一个空格，接着就能打参数
        return;
    }

    std::string line = std::format("{} 个匹配:", matches.size());
    for (const std::string& match : matches) {
        line += " " + match;
    }
    Print(std::move(line));
}

void Console::SetOpen(bool open) {
    m_Open = open;
    if (!open) {
        // 关闭时清空输入：否则下次打开会看到上次没提交的半行，
        // 更糟的是那些键已经被当成游戏输入吃掉了。
        m_Input.clear();
        m_HistoryCursor = m_History.size();
        m_HistoryDraft.clear();
    }
}

void Console::Toggle() {
    SetOpen(!m_Open);
}

bool Console::HandleEvent(const Event& event) {
    if (!m_Open) {
        return false; // 关着的时候不吞任何输入
    }

    switch (event.GetType()) {
        case EventType::TextInput: {
            const std::string& text = static_cast<const TextInputEvent&>(event).GetText();
            for (const char c : text) {
                // 只过滤 ASCII 控制字符；UTF-8 的多字节序列每个字节都 >= 0x80，
                // 不会被这里误伤。
                if (c != '\n' && c != '\r' && c != '\t') {
                    m_Input.push_back(c);
                }
            }
            return true;
        }

        case EventType::KeyPressed: {
            const auto& key = static_cast<const KeyPressedEvent&>(event);
            switch (key.GetKey()) {
                case Key::Backspace:
                    Backspace(); // 按住连续删字是正常需求，接受 repeat
                    return true;
                case Key::Enter:
                    if (!key.IsRepeat()) {
                        Submit();
                    }
                    return true;
                case Key::Up:
                    if (!key.IsRepeat()) {
                        HistoryUp();
                    }
                    return true;
                case Key::Down:
                    if (!key.IsRepeat()) {
                        HistoryDown();
                    }
                    return true;
                case Key::Tab:
                    if (!key.IsRepeat()) {
                        Complete();
                    }
                    return true;
                case Key::Escape:
                    if (!key.IsRepeat()) {
                        SetOpen(false);
                    }
                    return true;
                default:
                    // 其余按键一律吞掉：控制台打开时按 W 不该让角色走起来。
                    return true;
            }
        }

        default:
            return false; // 鼠标/窗口事件不管
    }
}

float Console::CursorAlpha(float timeSeconds) const {
    const float phase = std::fmod(std::max(timeSeconds, 0.0f) * 1.6f, 1.0f);
    return (phase < 0.5f) ? 1.0f : 0.25f;
}

} // namespace eva
