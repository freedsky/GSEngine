#include "platform/Timing.h"

#include "core/Log.h"

#include <chrono>
#include <thread>

#include <windows.h>

namespace eva {

PreciseSleeper::PreciseSleeper() {
    // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 需要 Win10 1803+。
    // 它让这一个定时器走高精度路径（约 0.5ms 粒度），不改变系统全局精度。
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr,
                                          CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    if (timer != nullptr) {
        m_Timer = timer;
    }
    // 失败不当场报错：targetFps 默认是 0（不限），很多进程根本不会调用 Sleep。
    // 真要用了，第一次 Sleep 时再警告。
}

PreciseSleeper::~PreciseSleeper() {
    if (m_Timer != nullptr) {
        CloseHandle(static_cast<HANDLE>(m_Timer));
        m_Timer = nullptr;
    }
}

bool PreciseSleeper::IsHighResolution() const noexcept {
    return m_Timer != nullptr;
}

void PreciseSleeper::Sleep(double seconds) {
    if (seconds <= 0.0) {
        return;
    }

    if (m_Timer != nullptr) {
        // SetWaitableTimer 的时间单位是 100 纳秒，负值表示相对当前时间。
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(seconds * 10'000'000.0);
        if (due.QuadPart == 0) {
            due.QuadPart = -1; // 至少 100ns：0 表示"立即"，语义上不是"睡一点"
        }

        if (SetWaitableTimer(static_cast<HANDLE>(m_Timer), &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(static_cast<HANDLE>(m_Timer), INFINITE);
            return;
        }
        // 定时器中途失效（罕见）：落到下面的 sleep_for，至少不把这一帧卡死。
    }

    if (!m_Reported) {
        m_Reported = true;
        EVA_LOG_WARN("PreciseSleeper: 无高精度定时器，退化为 sleep_for——"
                     "帧率上限会偏低（实测请求 15ms 实际睡 20ms，60fps 会跑成 34fps）");
    }
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
}

} // namespace eva
