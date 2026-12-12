#include "core/Profiler.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <ios>
#include <string>

#include "core/Log.h"

namespace eva {
namespace {

using SteadyClock = std::chrono::steady_clock;

// CSV 字段转义：名字里出现逗号/引号/换行时整体加引号，内部引号翻倍。
// 现在的作用域名都是 "Scene::Update" 这种，永远走不到引号分支——
// 但 CSV 是给表格软件读的，手写埋点的人迟早会写个带逗号的名字。
void WriteCsvField(std::ostream& out, const char* text) {
    const std::string_view value = (text != nullptr) ? std::string_view{text} : std::string_view{};

    const bool needsQuote = value.find_first_of(",\"\n\r") != std::string_view::npos;
    if (!needsQuote) {
        out << value;
        return;
    }

    out << '"';
    for (const char c : value) {
        if (c == '"') {
            out << '"'; // 转义："" 表示一个引号
        }
        out << c;
    }
    out << '"';
}

// "忘了 FrameMark" 只告警一次：埋点若散在每帧都会走到的路径上，
// 不设这道闸就会刷屏（M3.6 的音频与渲染器都栽在这上面）。
bool g_WarnedNoFrameMark = false;

} // namespace

double Profiler::NowMs() noexcept {
    // 以进程内第一次取时间为原点。steady_clock 的原始值可能很大，
    // 直接相减会丢低位精度；减掉原点后都是"开机以来第几毫秒"，量级小得多。
    static const SteadyClock::time_point origin = SteadyClock::now();
    return std::chrono::duration<double, std::milli>(SteadyClock::now() - origin).count();
}

Profiler& Profiler::Get() {
    static Profiler instance;
    return instance;
}

void Profiler::FrameMark() {
    const double now = NowMs();

    if (m_FrameOpen) {
        FrameData& slot = m_Frames[m_Head];
        slot.serial = ++m_Serial;
        slot.frameMs = now - m_FrameStartMs;
        // copy 而不是 move：m_Current 的容量要留着给下一帧复用，否则每帧都要
        // 重新分配一次 512 条的缓冲区。一条样本 24 字节，复制开销可忽略。
        slot.samples = m_Current;

        m_Head = (m_Head + 1) % kMaxFrames;
        m_Count = std::min(m_Count + 1, kMaxFrames);
    }

    if (m_Current.capacity() < kMaxSamplesPerFrame) {
        m_Current.reserve(kMaxSamplesPerFrame); // 一次到位，push_back 之后不会再分配
    }
    m_Current.clear();
    m_Depth = 0;
    m_FrameStartMs = now;
    m_FrameOpen = true;
}

bool Profiler::BeginScope(double* outStartMs, u16* outDepth) {
    if (!m_Enabled) {
        return false;
    }
    if (!m_FrameOpen) {
        if (!g_WarnedNoFrameMark) {
            g_WarnedNoFrameMark = true;
            EVA_LOG_WARN("Profiler: 还没调用过 FrameMark()，本次及之后的样本都会被丢弃");
        }
        return false;
    }
    if (m_Current.size() >= kMaxSamplesPerFrame) {
        return false; // 上限：profiler 不能成为卡顿源
    }

    *outStartMs = NowMs();
    *outDepth = m_Depth;
    ++m_Depth;
    return true;
}

void Profiler::EndScope(const char* name, double startMs, u16 depth) noexcept {
    // 无论采样与否，深度都要回退——否则一次丢弃会让后面所有样本的 depth 全错。
    if (m_Depth > 0) {
        --m_Depth;
    }
    if (!m_Enabled || m_Current.size() >= kMaxSamplesPerFrame) {
        return;
    }

    // startMs 是绝对时间戳，转成"相对本帧起点"更便于画瀑布图。
    PushSample(ProfileSample{name, startMs - m_FrameStartMs, NowMs() - startMs, depth});
}

void Profiler::PushSample(const ProfileSample& sample) noexcept {
    // 容量已在 FrameMark 里预留，且 size 受 kMaxSamplesPerFrame 限制，
    // 这里不会触发重新分配，因此 noexcept 成立。
    m_Current.push_back(sample);
}

const FrameData* Profiler::LastFrame() const {
    return FrameFromEnd(0);
}

const FrameData* Profiler::FrameFromEnd(usize back) const {
    if (back >= m_Count) {
        return nullptr;
    }

    // m_Head 是"下一次写入"的位置，所以最近写入的一帧在 m_Head - 1。
    // back 恒小于 m_Count ≤ kMaxFrames，不会下溢。
    const usize index = (m_Head + kMaxFrames - 1 - back) % kMaxFrames;
    return &m_Frames[index];
}

double Profiler::AverageFrameMs(usize frames) const {
    const usize count = std::min(frames, m_Count);
    if (count == 0) {
        return 0.0;
    }

    double sum = 0.0;
    for (usize i = 0; i < count; ++i) {
        sum += FrameFromEnd(i)->frameMs;
    }
    return sum / static_cast<double>(count);
}

bool Profiler::SaveCsv(std::string_view path, usize frames) const {
    const usize count = std::min(frames, m_Count);
    if (count == 0) {
        EVA_LOG_WARN("Profiler: 没有可导出的帧数据（FrameMark 是否在跑？）");
        return false;
    }

    std::ofstream out{std::string{path}, std::ios::binary | std::ios::trunc};
    if (!out) {
        EVA_LOG_WARN("Profiler: 无法写入 CSV {}", path);
        return false;
    }

    out.setf(std::ios::fixed);
    out.precision(4);

    out << "frame,frameMs,sample,depth,durationMs\n";

    // 从最旧的一帧开始写：CSV 按时间正序，表格软件里直接就是一条时间线。
    for (usize i = count; i > 0; --i) {
        const FrameData* frame = FrameFromEnd(i - 1);
        for (const ProfileSample& sample : frame->samples) {
            out << frame->serial << ',' << frame->frameMs << ',';
            WriteCsvField(out, sample.name);
            out << ',' << sample.depth << ',' << sample.durationMs << '\n';
        }
    }

    const bool ok = out.good();
    if (ok) {
        EVA_LOG_INFO("Profiler: 已导出 {} 帧到 {}", count, path);
    } else {
        EVA_LOG_WARN("Profiler: 写入 CSV 时出错 {}", path);
    }
    return ok;
}

void Profiler::Reset() {
    for (FrameData& frame : m_Frames) {
        frame.serial = 0;
        frame.frameMs = 0.0;
        frame.samples.clear();
    }
    m_Head = 0;
    m_Count = 0;
    m_Serial = 0;

    m_Current.clear();
    m_Depth = 0;
    m_FrameOpen = false;
    m_FrameStartMs = 0.0;
}

} // namespace eva
