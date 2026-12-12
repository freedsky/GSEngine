#pragma once

// 注意：这个头文件不包含 <chrono>。
// 时间相关的实现细节全部留在 Time.cpp 里，头文件只暴露接口。

namespace eva {

// 一帧的时间间隔，单位：秒。
// 引擎里所有时间运算统一用秒（float），见 docs/CONVENTIONS.md 第 6 节。
class TimeStep {
public:
    constexpr TimeStep() = default;

    // explicit：禁止 float 被悄悄转换成 TimeStep，
    // 写 TimeStep(0.25f) 才合法，直接 TimeStep ts = 0.25f; 会编译失败。
    explicit constexpr TimeStep(float seconds) noexcept : m_Seconds(seconds) {}

    [[nodiscard]] constexpr float Seconds() const noexcept { return m_Seconds; }
    [[nodiscard]] constexpr float Milliseconds() const noexcept { return m_Seconds * 1000.0f; }

private:
    float m_Seconds = 0.0f;
};

// 单调时钟：构造时清零，Now() 返回"从构造到现在"经过的秒数。
// 用 std::chrono::steady_clock，它的读数只增不减，不受系统对时影响。
class Clock {
public:
    Clock();

    [[nodiscard]] double Now() const noexcept;
    void Reset() noexcept;

private:
    double m_Start = 0.0;
};

} // namespace eva
