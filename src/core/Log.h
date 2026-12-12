#pragma once

#include <format>
#include <string_view>

namespace eva {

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
};

} // namespace eva

#define EVA_LOG_TRACE(...) \
    ::eva::Log::WriteF(::eva::LogLevel::Trace, __FILE__, __LINE__, __VA_ARGS__)

#define EVA_LOG_INFO(...) \
    ::eva::Log::WriteF(::eva::LogLevel::Info, __FILE__, __LINE__, __VA_ARGS__)

#define EVA_LOG_WARN(...) \
    ::eva::Log::WriteF(::eva::LogLevel::Warn, __FILE__, __LINE__, __VA_ARGS__)

#define EVA_LOG_ERROR(...) \
    ::eva::Log::WriteF(::eva::LogLevel::Error, __FILE__, __LINE__, __VA_ARGS__)

#define EVA_LOG_FATAL(...) \
    ::eva::Log::WriteF(::eva::LogLevel::Fatal, __FILE__, __LINE__, __VA_ARGS__)
