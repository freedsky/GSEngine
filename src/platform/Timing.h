#pragma once

// 高精度睡眠。存在的理由只有一个：
// std::this_thread::sleep_for 在 Windows 上按系统 tick（默认 15.6ms）取整，
// 请求"睡 15ms"实际会睡 31ms——拿它做帧率上限，60fps 会跑成 34fps。
//
// 本机实测（探针程序已删，数字记在这里）：
//   sleep_for(15.17ms)              → 平均 20.64ms，标准差 3.02
//   timeBeginPeriod(1) + sleep_for  → 平均 16.55ms，标准差 0.34
//   CREATE_WAITABLE_TIMER_HIGH_RESOLUTION → 平均 15.56ms，标准差 0.22
//
// 选第三种。它与第二种的精度同量级，但**只影响本进程的这一个定时器**：
// timeBeginPeriod 会把全局系统定时器精度改掉，所有进程都被迫提高唤醒频率，
// 笔记本上明显更费电——引擎没有理由替别人的进程做决定。

namespace eva {

class PreciseSleeper {
public:
    PreciseSleeper();
    ~PreciseSleeper();

    PreciseSleeper(const PreciseSleeper&) = delete;
    PreciseSleeper& operator=(const PreciseSleeper&) = delete;

    // 至少睡 seconds 秒。<= 0 直接返回。
    // 高精度定时器可用时误差约 ±0.3ms；否则退化为 sleep_for（会明显偏晚）。
    void Sleep(double seconds);

    // false = 系统不支持高精度定时器（Win10 1803 之前），Sleep 已退化。
    // 第一次 Sleep 时会打一条警告，调用方不必自己判断。
    [[nodiscard]] bool IsHighResolution() const noexcept;

private:
    // 存 void* 而不是 HANDLE：头文件不必包含 windows.h，
    // 换平台后端时这个头文件也不用改。语义是"平台睡眠器的句柄"。
    void* m_Timer = nullptr;
    bool m_Reported = false; // 退化警告只打一次，别按帧刷屏
};

} // namespace eva
