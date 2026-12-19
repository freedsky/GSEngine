#include "core/Log.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <string>

namespace gs {
namespace {

std::atomic<LogLevel> g_Level{LogLevel::Trace};
std::mutex g_WriteMutex;
bool g_ColorEnabled = false;

// 接收器表：固定数组（最多 kMaxSinks 个），不引入 std::function / 堆分配。
// 锁序约定：Write 先持有 g_WriteMutex，再短暂持有 g_SinkMutex 做快照；
// AddSink/RemoveSink 只拿 g_SinkMutex，不会与 g_WriteMutex 形成环。
struct SinkEntry {
    Log::Sink fn = nullptr;
    void* user = nullptr;
};
std::mutex g_SinkMutex;
SinkEntry g_Sinks[Log::kMaxSinks];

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

    const std::string level = GetEnv("GS_LOG_LEVEL");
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
    // 先清接收器：进程退出阶段面板/宿主可能已销毁，回调里的裸指针不能再用。
    {
        std::lock_guard<std::mutex> sinkLock(g_SinkMutex);
        for (SinkEntry& entry : g_Sinks) {
            entry.fn = nullptr;
            entry.user = nullptr;
        }
    }
    std::lock_guard<std::mutex> lock(g_WriteMutex);
    std::fflush(stdout);
    std::fflush(stderr);
    g_ColorEnabled = false;
}

void Log::AddSink(Sink sink, void* user) {
    if (sink == nullptr) {
        return;
    }
    bool full = false;
    {
        std::lock_guard<std::mutex> lock(g_SinkMutex);
        for (const SinkEntry& entry : g_Sinks) {
            if (entry.fn == sink && entry.user == user) {
                return; // 重复登记：幂等
            }
        }
        bool placed = false;
        for (SinkEntry& entry : g_Sinks) {
            if (entry.fn == nullptr) {
                entry.fn = sink;
                entry.user = user;
                placed = true;
                break;
            }
        }
        full = !placed;
    }
    if (full) {
        // 锁外告警（此时 g_WriteMutex 未被持有，可安全写日志）。
        GS_LOG_WARN("Log: 接收器已达上限 {}，新接收器被忽略", kMaxSinks);
    }
}

void Log::RemoveSink(Sink sink, void* user) {
    if (sink == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_SinkMutex);
    for (SinkEntry& entry : g_Sinks) {
        if (entry.fn == sink && entry.user == user) {
            entry.fn = nullptr;
            entry.user = nullptr;
            return;
        }
    }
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

    // 分发接收器：先快照到栈上（释放 g_SinkMutex，允许回调里 Add/RemoveSink），
    // 但仍持有 g_WriteMutex——保证多个线程写日志时终端顺序与接收器顺序一致。
    // 回调里不要打日志（会撞上未递归的 g_WriteMutex，自锁）。
    SinkEntry local[kMaxSinks];
    {
        std::lock_guard<std::mutex> sinkLock(g_SinkMutex);
        for (std::size_t i = 0; i < kMaxSinks; ++i) {
            local[i] = g_Sinks[i];
        }
    }
    for (const SinkEntry& entry : local) {
        if (entry.fn != nullptr) {
            entry.fn(entry.user, level, text);
        }
    }
}

} // namespace gs
