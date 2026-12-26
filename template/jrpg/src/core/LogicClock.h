#pragma once

// 统一逻辑时钟：把「真实帧间隔」变成「可暂停、可变速、固定步长的逻辑步」。
//
// 背景（框架设计原则 3/5）：战斗/探索等核心逻辑必须是确定性、可复现的；
// 表现层看到的 timeScale、暂停、子弹时间只影响逻辑步推进的快慢，不能改变每步的语义。
//
// 用法（JRPGRuntime 在 OnFixedUpdate 中调用）：
//   const int steps = clock.Advance(engineFixedDt);
//   for (int i = 0; i < steps; ++i) { /* 每个逻辑步：驱动 systems */ }
//
// 语义：
//   - Pause：完全冻结逻辑时钟（不累积 remainder，不产生逻辑步）；
//   - TimeScale：逻辑时间倍率 [0, kMaxTimeScale]（0 等价冻结；2 表示两步真实时间走两步逻辑步）；
//   - FixedStep：一个逻辑步的时长（秒），默认 1/60；
//   - Advance 返回本次要执行的逻辑步数（0..kMaxStepsPerAdvance），并把累计时间/总步数推进；
//   - 单次 Advance 最多吐出 kMaxStepsPerAdvance 步，超出部分的累积时间被丢弃（防 spiral of death）。

#include <cstdint>

namespace jrpg {

class LogicClock {
public:
    static constexpr float kDefaultFixedStep = 1.0f / 60.0f;
    static constexpr float kMaxTimeScale = 8.0f;
    static constexpr int kMaxStepsPerAdvance = 8;

    explicit LogicClock(float fixedStepSeconds = kDefaultFixedStep) noexcept;

    // 配置
    void SetFixedStep(float seconds) noexcept; // 低于 kMinFixedStep 钳到 kMinFixedStep
    [[nodiscard]] float FixedStep() const noexcept { return static_cast<float>(m_FixedStep); }

    void SetPaused(bool paused) noexcept { m_Paused = paused; }
    [[nodiscard]] bool Paused() const noexcept { return m_Paused; }
    void TogglePause() noexcept { m_Paused = !m_Paused; }

    void SetTimeScale(float scale) noexcept; // 钳制到 [0, kMaxTimeScale]
    [[nodiscard]] float TimeScale() const noexcept { return static_cast<float>(m_TimeScale); }

    // 推进一个引擎固定步；返回应执行的逻辑步数。
    // engineFixedDt <= 0 或暂停时返回 0 且不改变累积器。
    int Advance(float engineFixedDt) noexcept;

    // 查询
    [[nodiscard]] std::uint64_t FixedTicks() const noexcept { return m_FixedTicks; }
    [[nodiscard]] double ElapsedSeconds() const noexcept { return m_Elapsed; }
    [[nodiscard]] double Accumulator() const noexcept { return m_Accumulator; }

    // 重置时间推进状态（保留暂停/倍率/步长配置）。
    void Reset() noexcept;

private:
    static constexpr double kMinFixedStep = 0.001;

    double m_FixedStep = kDefaultFixedStep;
    double m_TimeScale = 1.0;
    double m_Accumulator = 0.0;
    double m_Elapsed = 0.0;
    std::uint64_t m_FixedTicks = 0;
    bool m_Paused = false;
};

} // namespace jrpg
