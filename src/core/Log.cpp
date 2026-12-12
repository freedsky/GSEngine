#include "core/Log.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <string>

namespace eva {
namespace {

std::atomic<LogLevel> g_Level{LogLevel::Trace};
std::mutex g_WriteMutex;
bool g_ColorEnabled = false;

constexpr const char* kColorReset = "\x1b[0m";

const char* ColorCode(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Trace: return "\x1b[90m";      // 灰
        case LogLevel::Info:  return "\x1b[37m";      // 白
        case LogLevel::Warn:  return "\x1b[33m";      // 黄
        case LogLevel::Error: return "\x1b[31m";      // 红
        case LogLevel::Fatal: return "\x1b[1;91m";    // 粗体亮红
        default:              return "";
    }
}

// 读取环境变量。Windows 下用 _dupenv_s，避免 MSVC 的 C4996；
// 其他平台仍用标准 getenv。找不到时返回空字符串。
std::string GetEnv(const char* name) {
#if defined(_WIN32)
    char* buffer = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr) {
        std::free(buffer);
        return {};
    }
    std::string value{buffer};
    std::free(buffer);
    return value;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string{value} : std::string{};
#endif
}

// 只在确实支持 ANSI 的终端里开颜色：
// Windows Terminal 设置 WT_SESSION；旧 conhost 不设置，VS 输出窗口也不是终端。
bool DetectColorSupport() {
#if defined(_WIN32)
    return !GetEnv("WT_SESSION").empty() || !GetEnv("ANSICON").empty();
#else
    return !GetEnv("TERM").empty();
#endif
}

const char* ShortFile(const char* path) noexcept {
    if (path == nullptr) {
        return "<unknown>";
    }
    const char* name = path;
    for (const char* p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            name = p + 1;
        }
    }
    return name;
}

void FormatLocalTime(char* buffer, std::size_t size) noexcept {
    using namespace std::chrono;

    const auto now = system_clock::now();
    const auto millis = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t seconds = system_clock::to_time_t(now);

    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif

    std::snprintf(buffer, size, "%02d:%02d:%02d.%03d",
                  local.tm_hour, local.tm_min, local.tm_sec,
                  static_cast<int>(millis.count()));
}

} // namespace

const char* Log::LevelName(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Fatal: return "FATAL";
        case LogLevel::Off:   return "OFF";
        default:              return "UNKNOWN";
    }
}

bool Log::IsEnabled(LogLevel level) noexcept {
    return level != LogLevel::Off &&
           static_cast<int>(level) >= static_cast<int>(g_Level.load(std::memory_order_relaxed));
}

void Log::Init() {
    g_ColorEnabled = DetectColorSupport();

    const std::string level = GetEnv("EVA_LOG_LEVEL");
    if (!level.empty()) {
        const std::string_view value{level};
        if (value == "trace") {
            SetLevel(LogLevel::Trace);
        } else if (value == "info") {
            SetLevel(LogLevel::Info);
        } else if (value == "warn") {
            SetLevel(LogLevel::Warn);
        } else if (value == "error") {
            SetLevel(LogLevel::Error);
        } else if (value == "off") {
            SetLevel(LogLevel::Off);
        }
    }
}

void Log::Shutdown() {
    std::lock_guard<std::mutex> lock(g_WriteMutex);
    std::fflush(stdout);
    std::fflush(stderr);
    g_ColorEnabled = false;
}

void Log::SetLevel(LogLevel level) noexcept {
    g_Level.store(level, std::memory_order_relaxed);
}

LogLevel Log::GetLevel() noexcept {
    return g_Level.load(std::memory_order_relaxed);
}

void Log::Write(LogLevel level, const char* file, int line, std::string_view message) {
    if (!IsEnabled(level)) {
        return;
    }

    char timeBuffer[16]{};
    FormatLocalTime(timeBuffer, sizeof(timeBuffer));

    const std::string text = std::format("[{}][{:<5}][{}:{}] {}",
                                         timeBuffer,
                                         LevelName(level),
                                         ShortFile(file),
                                         line,
                                         message);

    std::lock_guard<std::mutex> lock(g_WriteMutex);
    std::FILE* stream = (level >= LogLevel::Error) ? stderr : stdout;

    if (g_ColorEnabled) {
        std::fputs(ColorCode(level), stream);
        std::fputs(text.c_str(), stream);
        std::fputs(kColorReset, stream);
        std::fputc('\n', stream);
    } else {
        std::fputs(text.c_str(), stream);
        std::fputc('\n', stream);
    }
    std::fflush(stream);
}

} // namespace eva
