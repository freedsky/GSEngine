#pragma once

#include <cstddef>
#include <format>
#include <string_view>

namespace gs {

enum class LogLevel : int {
    Trace = 0,
    Info,
    Warn,
    Error,
    Fatal,
    Off
};

// 全局日志。线程安全，输出到 stdout（Error/Fatal 走 stderr）。
// 颜色只在支持 ANSI 的终端启用（Windows Terminal / Linux TERM），
// VS 的"输出"窗口不会出现转义字符。
class Log {
public:
    static void Init();
    static void Shutdown();

    static void SetLevel(LogLevel level) noexcept;
    [[nodiscard]] static LogLevel GetLevel() noexcept;
    [[nodiscard]] static bool IsEnabled(LogLevel level) noexcept;

    [[nodiscard]] static const char* LevelName(LogLevel level) noexcept;

    // 已格式化好的消息；通常不直接调用，用下面的宏。
    static void Write(LogLevel level, const char* file, int line, std::string_view message);

    // 运行时格式化：允许 fmt 是变量，便于封装自己的日志函数。
    template <typename... Args>
    static void WriteF(LogLevel level, const char* file, int line,
                       std::string_view fmt, Args&&... args) {
        if (!IsEnabled(level)) {
            return;
        }
        Write(level, file, line, std::vformat(fmt, std::make_format_args(args...)));
    }

    // ---- 日志接收器（C5，编辑器控制台面板用）----
    // 接收器拿到的是**已格式化行**的副本（与终端输出同一份文本，含时间/级别/文件行）：
    //   "void (*)(void* user, LogLevel level, std::string_view message)"
    //
    // 线程约定（重要）：
    //   - Log 可从任意线程写（如音频线程），接收器**必须自行保证线程安全**；
    //   - 接收器在 Write 的日志锁内同步调用以保证顺序，**绝不能在回调里再打日志**
    //     （会递归/自锁）；需要保存消息就拷贝 message；
    //   - 最多同时登记 kMaxSinks 个接收器；AddSink 按 (sink, user) 去重，
    //     RemoveSink 精确移除同一对；Shutdown 会清空全部接收器。
    using Sink = void (*)(void* user, LogLevel level, std::string_view message);
    static constexpr std::size_t kMaxSinks = 8;

    static void AddSink(Sink sink, void* user);
    static void RemoveSink(Sink sink, void* user);
};

} // namespace gs

#define GS_LOG_TRACE(...) \
    ::gs::Log::WriteF(::gs::LogLevel::Trace, __FILE__, __LINE__, __VA_ARGS__)

#define GS_LOG_INFO(...) \
    ::gs::Log::WriteF(::gs::LogLevel::Info, __FILE__, __LINE__, __VA_ARGS__)

#define GS_LOG_WARN(...) \
    ::gs::Log::WriteF(::gs::LogLevel::Warn, __FILE__, __LINE__, __VA_ARGS__)

#define GS_LOG_ERROR(...) \
    ::gs::Log::WriteF(::gs::LogLevel::Error, __FILE__, __LINE__, __VA_ARGS__)

#define GS_LOG_FATAL(...) \
    ::gs::Log::WriteF(::gs::LogLevel::Fatal, __FILE__, __LINE__, __VA_ARGS__)
