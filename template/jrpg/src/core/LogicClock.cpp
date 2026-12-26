#include "core/LogicClock.h"

#include <algorithm>

namespace jrpg {
namespace {
// 浮点累积比较容差：固定步 1/60 无法用二进制精确表示，不设容差会偶发少走一步。
constexpr double kStepEpsilon = 1e-9;
} // namespace

LogicClock::LogicClock(float fixedStepSeconds) noexcept {
    SetFixedStep(fixedStepSeconds);
}

void LogicClock::SetFixedStep(float seconds) noexcept {
    m_FixedStep = std::max(static_cast<double>(seconds), kMinFixedStep);
}

void LogicClock::SetTimeScale(float scale) noexcept {
    m_TimeScale = std::clamp(static_cast<double>(scale), 0.0, static_cast<double>(kMaxTimeScale));
}

int LogicClock::Advance(float engineFixedDt) noexcept {
    if (m_Paused || !(engineFixedDt > 0.0f) || !(m_TimeScale > 0.0)) {
        return 0;
    }
    m_Accumulator += static_cast<double>(engineFixedDt) * m_TimeScale;

    int steps = 0;
    while (steps < kMaxStepsPerAdvance &&
           m_Accumulator + kStepEpsilon >= m_FixedStep) {
        m_Accumulator -= m_FixedStep;
        if (m_Accumulator < 0.0) {
            m_Accumulator = 0.0;
        }
        ++steps;
    }
    if (steps == kMaxStepsPerAdvance && m_Accumulator + kStepEpsilon >= m_FixedStep) {
        // 掉帧/卡顿导致积压：丢弃超额累积，避免下一帧继续滚雪球（防 spiral of death）。
        m_Accumulator = 0.0;
    }

    m_FixedTicks += static_cast<std::uint64_t>(steps);
    m_Elapsed += static_cast<double>(steps) * m_FixedStep;
    return steps;
}

void LogicClock::Reset() noexcept {
    m_Accumulator = 0.0;
    m_Elapsed = 0.0;
    m_FixedTicks = 0;
}

} // namespace jrpg
