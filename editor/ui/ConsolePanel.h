#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "core/Log.h"

namespace gs::editor {

struct EditorContext;

// 面板里的一条日志记录（已格式化行 + 级别；级别用于过滤与上色）。
struct LogRecord {
    gs::LogLevel level = gs::LogLevel::Info;
    std::string text;
};

// 控制台面板（M2）：实时日志流 + 级别过滤 / 清空 / 自动滚动 + 命令输入。
//
// 日志缓冲是进程内共享的静态存储（LogStore，见 .cpp）：
//   - main 在构造 Application 之前调用 InstallLogCapture()，连图形后端启动日志都能接住；
//   - 接收器只做加锁 push + 环形裁剪，不碰 ImGui、不打日志（可在任意线程回调）；
//   - EditorLayer::OnDetach（ImGuiBackend::Shutdown 之前）调用 ShutdownLogCapture() 反注册；
//   - 面板在 UI 线程读取静态存储，用版本号判断是否有新条目，只在变化时拷贝快照。
class ConsolePanel {
public:
    static constexpr std::size_t kMaxRecords = 4096;
    static constexpr std::size_t kMaxInputLength = 512;

    ConsolePanel() = default;
    ~ConsolePanel() = default;

    ConsolePanel(const ConsolePanel&) = delete;
    ConsolePanel& operator=(const ConsolePanel&) = delete;

    // 安装全局日志接收器（幂等：重复调用只登记一次）。建议在 Log::Init 之后尽早调用。
    static void InstallLogCapture();
    // 反注册全局日志接收器（幂等）。必须在 ImGui 后端销毁之前调用。
    static void ShutdownLogCapture();
    // 清空已捕获的日志（「清空」按钮用）。
    static void ClearLogRecords();

    void Draw(EditorContext& ctx);

private:
    // 存储版本号变化时才重建快照（避免每帧拷贝整份日志）。
    void RefreshSnapshot();

    std::vector<LogRecord> m_Snapshot;
    unsigned long long m_SeenVersion = 0;

    // 过滤开关（Fatal 随 Error 一起显示）。
    bool m_ShowTrace = false;
    bool m_ShowInfo = true;
    bool m_ShowWarn = true;
    bool m_ShowError = true;

    bool m_AutoScroll = true;
    bool m_ScrollLogToBottom = false;
    bool m_ScrollOutputToBottom = false;
    bool m_FocusInput = false;

    char m_InputBuffer[kMaxInputLength] = {};
};

} // namespace gs::editor
