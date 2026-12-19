#include "editor/ui/ConsolePanel.h"

#include <algorithm>
#include <cfloat>
#include <deque>
#include <format>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "imgui.h"

#include "core/Log.h"
#include "editor/core/EditorContext.h"
#include "editor/ui/EditorLayout.h"
#include "foundation/Console.h"

namespace gs::editor {
namespace {

// 进程内共享的日志环形缓冲：静态存储的生命周期覆盖整个进程，避免
// "面板已销毁、日志回调还持有面板指针"的悬空风险（接收器的 user 传 nullptr）。
struct LogStore {
    std::mutex mutex;
    std::deque<LogRecord> records;
    unsigned long long version = 1; // 0 保留给"尚未看过"
};

LogStore& Store() {
    static LogStore s_Store;
    return s_Store;
}

// Log::Sink 回调：只做加锁 push + 裁剪。绝不在这里打日志或调用 ImGui
// （日志可能来自音频等非主线程，且 Log::Write 正持有日志锁）。
void OnLogMessage(void* user, gs::LogLevel level, std::string_view message) {
    (void)user;
    LogStore& store = Store();
    std::lock_guard<std::mutex> lock(store.mutex);
    store.records.push_back(LogRecord{level, std::string{message}});
    while (store.records.size() > ConsolePanel::kMaxRecords) {
        store.records.pop_front();
    }
    ++store.version;
}

ImVec4 LevelColor(gs::LogLevel level) {
    switch (level) {
        case gs::LogLevel::Trace: return ImVec4(0.56f, 0.58f, 0.63f, 1.0f); // 灰
        case gs::LogLevel::Warn:  return ImVec4(1.00f, 0.82f, 0.35f, 1.0f); // 黄
        case gs::LogLevel::Error: return ImVec4(1.00f, 0.42f, 0.38f, 1.0f); // 红
        case gs::LogLevel::Fatal: return ImVec4(1.00f, 0.25f, 0.25f, 1.0f); // 亮红
        case gs::LogLevel::Info:
        default:                  return ImVec4(0.86f, 0.88f, 0.92f, 1.0f); // 白
    }
}

} // namespace

void ConsolePanel::InstallLogCapture() {
    gs::Log::AddSink(&OnLogMessage, nullptr);
}

void ConsolePanel::ShutdownLogCapture() {
    gs::Log::RemoveSink(&OnLogMessage, nullptr);
}

void ConsolePanel::ClearLogRecords() {
    LogStore& store = Store();
    std::lock_guard<std::mutex> lock(store.mutex);
    store.records.clear();
    ++store.version;
}

void ConsolePanel::RefreshSnapshot() {
    LogStore& store = Store();
    {
        std::lock_guard<std::mutex> lock(store.mutex);
        if (store.version == m_SeenVersion) {
            return;
        }
        m_Snapshot.assign(store.records.begin(), store.records.end());
        m_SeenVersion = store.version;
    }
    if (m_AutoScroll) {
        m_ScrollLogToBottom = true;
    }
}

void ConsolePanel::Draw(EditorContext& ctx) {
    if (!ctx.showConsole) {
        return; // 面板隐藏（视图菜单/右上角关闭）：不提交窗口，停靠页随之隐藏
    }
    if (!ImGui::Begin(kConsoleWindow, &ctx.showConsole, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    RefreshSnapshot();

    // ---- 顶部工具条：级别过滤 / 清空 / 自动滚动 ----
    ImGui::Checkbox("Trace", &m_ShowTrace);
    ImGui::SameLine();
    ImGui::Checkbox("Info", &m_ShowInfo);
    ImGui::SameLine();
    ImGui::Checkbox("Warn", &m_ShowWarn);
    ImGui::SameLine();
    ImGui::Checkbox("Error", &m_ShowError);
    ImGui::SameLine();
    if (ImGui::SmallButton("清空")) {
        ClearLogRecords();
        m_SeenVersion = 0; // 强制下一帧重建空快照
        ctx.console.ClearOutput();
    }
    ImGui::SameLine();
    ImGui::Checkbox("自动滚动", &m_AutoScroll);
    ImGui::Separator();

    const float inputHeight = ImGui::GetFrameHeightWithSpacing();
    const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
    const auto& outputLines = ctx.console.OutputLines();
    const int outputLinesSeen = std::min<int>(static_cast<int>(outputLines.size()), 6);
    const float outputHeight =
        outputLinesSeen > 0
            ? (outputLinesSeen * lineHeight + ImGui::GetStyle().WindowPadding.y * 2.0f)
            : 0.0f;

    const auto levelVisible = [this](gs::LogLevel level) {
        switch (level) {
            case gs::LogLevel::Trace: return m_ShowTrace;
            case gs::LogLevel::Info:  return m_ShowInfo;
            case gs::LogLevel::Warn:  return m_ShowWarn;
            case gs::LogLevel::Error:
            case gs::LogLevel::Fatal: return m_ShowError;
            default:                  return true;
        }
    };

    // ---- 日志区（占据剩余高度）----
    const float reserved =
        inputHeight + (outputHeight > 0.0f ? outputHeight + lineHeight + 6.0f : 0.0f);
    ImGui::BeginChild("##console_log", ImVec2(0.0f, -reserved), true,
                      ImGuiWindowFlags_HorizontalScrollbar);
    for (const LogRecord& record : m_Snapshot) {
        if (!levelVisible(record.level)) {
            continue;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, LevelColor(record.level));
        ImGui::TextUnformatted(record.text.c_str());
        ImGui::PopStyleColor();
    }
    if (m_ScrollLogToBottom) {
        ImGui::SetScrollHereY(1.0f);
        m_ScrollLogToBottom = false;
    }
    ImGui::EndChild();

    // ---- 命令输出区（最近若干行，可滚动查看全部输出）----
    if (outputLinesSeen > 0) {
        ImGui::TextDisabled("命令输出");
        ImGui::BeginChild("##console_output", ImVec2(0.0f, outputHeight), true);
        for (const std::string& line : outputLines) {
            ImGui::TextUnformatted(line.c_str());
        }
        if (m_ScrollOutputToBottom) {
            ImGui::SetScrollHereY(1.0f);
            m_ScrollOutputToBottom = false;
        }
        ImGui::EndChild();
    }

    // ---- 命令输入行 ----
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (m_FocusInput) {
        ImGui::SetKeyboardFocusHere();
        m_FocusInput = false;
    }
    if (ImGui::InputTextWithHint("##console_input", "输入命令（help 查看全部）", m_InputBuffer,
                                 sizeof(m_InputBuffer),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
        const std::string line = m_InputBuffer;
        m_InputBuffer[0] = '\0';
        if (!line.empty()) {
            // 回显输入行，再执行（输出直接进 Console::OutputLines）。
            ctx.console.Print(std::format("> {}", line));
            ctx.console.Execute(line);
            m_ScrollOutputToBottom = true;
        }
        m_FocusInput = true; // 回车后保持输入焦点，方便连续输入
    }

    ImGui::End();
}

} // namespace gs::editor
