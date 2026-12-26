#include "core/Rng.h"

namespace jrpg {

Rng::Rng(std::uint64_t seed, std::uint64_t stream) noexcept {
    Seed(seed, stream);
}

void Rng::Seed(std::uint64_t seed, std::uint64_t stream) noexcept {
    m_Increment = (stream << 1u) | 1u;
    m_State = 0u;
    (void)CoreNext(); // PCG 标准播种流程：先推进状态再混入种子
    m_State += seed;
    (void)CoreNext();

    m_Recording = false;
    m_Recorded.clear();
    m_Replaying = false;
    m_ReplayExhausted = false;
    m_ReplayCursor = 0;
    m_ReplayValues.clear();
}

std::uint32_t Rng::CoreNext() noexcept {
    const std::uint64_t old = m_State;
    m_State = old * 6364136223846793005ull + m_Increment;

    const std::uint32_t xorshifted = static_cast<std::uint32_t>(((old >> 18u) ^ old) >> 27u);
    const std::uint32_t rot = static_cast<std::uint32_t>(old >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((~rot + 1u) & 31u));
}

std::uint32_t Rng::NextU32() {
    if (m_Replaying) {
        if (m_ReplayCursor < m_ReplayValues.size()) {
            return m_ReplayValues[m_ReplayCursor++];
        }
        // 重放数据耗尽：记录标记，返回确定性占位值（不偷偷续生真实随机，避免回归悄悄漂移）。
        m_ReplayExhausted = true;
        return 0u;
    }

    const std::uint32_t value = CoreNext();
    if (m_Recording) {
        m_Recorded.push_back(value);
    }
    return value;
}

std::uint64_t Rng::NextU64() {
    const std::uint64_t high = NextU32();
    return (high << 32u) | NextU32();
}

std::uint32_t Rng::Below(std::uint32_t bound) {
    if (bound == 0u) {
        return 0u;
    }
    const std::uint32_t threshold = (0u - bound) % bound; // 2^32 % bound
    for (;;) {
        const std::uint32_t value = NextU32();
        if (value >= threshold) {
            return value % bound;
        }
    }
}

std::int32_t Rng::UniformInt(std::int32_t lo, std::int32_t hi) {
    if (hi <= lo) {
        return lo;
    }
    const std::uint32_t span = static_cast<std::uint32_t>(hi - lo) + 1u;
    return lo + static_cast<std::int32_t>(Below(span));
}

float Rng::NextFloat() {
    return static_cast<float>(NextU32() >> 8u) * (1.0f / 16777216.0f);
}

float Rng::UniformFloat(float lo, float hi) {
    if (!(hi > lo)) {
        return lo;
    }
    return lo + (hi - lo) * NextFloat();
}

bool Rng::Chance(float probability) {
    if (!(probability > 0.0f)) {
        return false;
    }
    if (probability >= 1.0f) {
        return true;
    }
    return NextFloat() < probability;
}

void Rng::BeginRecording() {
    m_Replaying = false;
    m_ReplayExhausted = false;
    m_ReplayCursor = 0;
    m_ReplayValues.clear();
    m_Recorded.clear();
    m_Recording = true;
}

std::vector<std::uint32_t> Rng::EndRecording() {
    m_Recording = false;
    return std::move(m_Recorded);
}

void Rng::BeginReplay(const std::vector<std::uint32_t>& values) {
    m_Recording = false;
    m_Recorded.clear();
    m_Replaying = true;
    m_ReplayExhausted = false;
    m_ReplayCursor = 0;
    m_ReplayValues = values;
}

void Rng::EndReplay() noexcept {
    m_Replaying = false;
    m_ReplayExhausted = false;
    m_ReplayCursor = 0;
    m_ReplayValues.clear();
}

bool Rng::ReplayComplete() const noexcept {
    return m_Replaying && !m_ReplayExhausted && m_ReplayCursor == m_ReplayValues.size();
}

std::size_t Rng::ReplayRemaining() const noexcept {
    if (!m_Replaying || m_ReplayCursor >= m_ReplayValues.size()) {
        return 0;
    }
    return m_ReplayValues.size() - m_ReplayCursor;
}

void Rng::Restore(State state) noexcept {
    m_State = state.state;
    m_Increment = state.increment | 1u;
    m_Replaying = false;
    m_ReplayExhausted = false;
    m_ReplayCursor = 0;
    m_ReplayValues.clear();
}

} // namespace jrpg
