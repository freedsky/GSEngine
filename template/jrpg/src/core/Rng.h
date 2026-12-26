#pragma once

// 可播种、可记录、可重放的确定性随机数（PCG32）。
//
// 为什么框架自带而不是直接用引擎 gs::Rng：
//   ① 文件名 core/Rng.h 会与引擎公开头 core/Rng.h 同名冲突（项目 include 路径把 src/ 放最前）；
//   ② 框架需要的不只是「同种子可复现」，还有「记录一次运行的随机序列 → 重放」用于回放与回归。
//
// 语义：
//   - 算法写死（PCG32，state + inc 两 u64），跨 VS 版本/机器输出一致；
//   - 不是线程安全：每个系统/战斗各持一个 Rng（由 GameContext 持有根实例，F1 可派生独立 stream）；
//   - 记录（BeginRecording/EndRecording）记录所有 NextU32 原始输出，重放（BeginReplay）按原顺序回放，
//     上层派生值（UniformInt/NextFloat...）因此逐位一致；
//   - 存档只存 Capture() 的 state/inc（不是种子：抽过 N 次之后只凭种子复现不出下一次）。

#include <cstdint>
#include <vector>

namespace jrpg {

class Rng {
public:
    static constexpr std::uint64_t kDefaultSeed = 0x853C49E6748FEA9Bull;

    explicit Rng(std::uint64_t seed = kDefaultSeed, std::uint64_t stream = 0) noexcept;
    ~Rng() = default;

    // 重置为某个种子（同时重置记录/重放状态）。
    void Seed(std::uint64_t seed, std::uint64_t stream = 0) noexcept;

    // 原始输出 [0, 2^32)。
    std::uint32_t NextU32();

    // [0, 2^64)。
    std::uint64_t NextU64();

    // [0, bound) 的均匀整数；bound == 0 返回 0（拒绝采样，避免取模偏差）。
    std::uint32_t Below(std::uint32_t bound);

    // [lo, hi] 闭区间整数；hi <= lo 返回 lo。
    std::int32_t UniformInt(std::int32_t lo, std::int32_t hi);

    // [0, 1) 的 float（取高 24 位，结果严格小于 1）。
    float NextFloat();

    // [lo, hi) 浮点；hi <= lo 返回 lo。
    float UniformFloat(float lo, float hi);

    // 概率判定：p <= 0 恒 false，p >= 1 恒 true。
    bool Chance(float probability);

    // ---- 记录 / 重放 ----
    void BeginRecording();
    [[nodiscard]] std::vector<std::uint32_t> EndRecording();
    [[nodiscard]] bool Recording() const noexcept { return m_Recording; }

    // values 为空也允许（随后任何 NextU32 立即触发 exhausted）。
    void BeginReplay(const std::vector<std::uint32_t>& values);
    void EndReplay() noexcept;
    [[nodiscard]] bool Replaying() const noexcept { return m_Replaying; }
    [[nodiscard]] bool ReplayComplete() const noexcept;
    [[nodiscard]] bool ReplayExhausted() const noexcept { return m_ReplayExhausted; }
    [[nodiscard]] std::size_t ReplayRemaining() const noexcept;

    // ---- 存档 ----
    struct State {
        std::uint64_t state = 0;
        std::uint64_t increment = 1;
    };
    [[nodiscard]] State Capture() const noexcept { return {m_State, m_Increment}; }
    // 恢复 state/inc；inc 强制为奇数（存档被手改坏退化时也保持合法 PCG 序列）。
    void Restore(State state) noexcept;

private:
    std::uint32_t CoreNext() noexcept;

    std::uint64_t m_State = 0;
    std::uint64_t m_Increment = 1;

    bool m_Recording = false;
    std::vector<std::uint32_t> m_Recorded;

    bool m_Replaying = false;
    bool m_ReplayExhausted = false;
    std::size_t m_ReplayCursor = 0;
    std::vector<std::uint32_t> m_ReplayValues;
};

} // namespace jrpg
