#pragma once

// ---- 确定性随机数（M6.0）----------------------------------------------------
//
// 用途：遇敌步数、伤害浮动、掉落、暴击（留接口）、战斗出手顺序的初始扰动。
// 这些东西的共同要求不是"随机性多好"，而是**可复现**：
// 同一个存档读两次，接下来遇到的敌人、打出的伤害必须一模一样，否则
// "读档大法"就变成"读档抽奖"，而且 bug 也复现不出来。
//
// ---- 为什么不用 std::mt19937 + std::uniform_int_distribution ----
// 1. **分布的自实现不保证一致**：标准只规定 `uniform_int_distribution` 的语义，
//    没说怎么实现（是否用拒绝采样、用什么常数）。换 VS 版本 / 换编译器，
//    同一颗种子的输出就可能不同——存档跨版本就废了。
// 2. **状态太大**：mt19937 的状态是 2.5KB（624 个 u32），存档要写进去；
//    而且它必须整体保存，不能"记住当前值"。
// 3. **本身慢**：每次取数要做 tempering 与批量刷新，游戏侧根本不需要这个质量。
//
// ---- 为什么是 PCG32 ----
// 状态只有 16 字节（state + inc），一次乘法一次移位就出数；
// 统计质量远好于 xorshift，且算法在论文里写死、各处实现一致——只要乘法不溢出
// （用 u64 做 u64×u64 的低 64 位，C++ 无符号溢出是明确定义的），结果就跨平台一致。
//
// ---- 存档要存什么 ----
// 存 **state + inc**，不是存种子。理由很直接：已经抽过 37 次之后，光有种子是
// 复现不出第 38 次的（除非把前面 37 次再跑一遍，而那 37 次的结果取决于玩家做了什么）。
// `State()` / `Restore()` 就是给存档用的。

#include "core/Types.h"

namespace eva {

// 线性同余 + 输出置换（PCG32，Melissa O'Neill 2014）。
//
// 用法：
//     eva::Rng rng{seed};              // 种子来自存档或 time(nullptr)
//     int steps = rng.UniformInt(8, 16);
//     if (rng.Chance(0.15f)) { ... }
//
// 这个类**不线程安全**：每个需要随机的东西各持一个，别共享。
// 也不用给全局实例——全局随机数是"存档里没法还原"的经典来源。
class Rng {
public:
    // 默认种子固定（不是 time）：默认构造的 Rng 也必须是可复现的，
    // 否则"忘了传种子"就成了隐蔽的不确定性来源。要真随机请显式传种子。
    static constexpr u64 kDefaultSeed = 0x853C49E6748FEA9Bull;

    Rng() noexcept { Seed(kDefaultSeed); }
    explicit Rng(u64 seed, u64 sequence = 0) noexcept { Seed(seed, sequence); }

    // 重置为某个种子。sequence 用于"同一颗种子派生多条独立序列"，
    // 一般传 0；战斗与地图各持一个 Rng 时可以用它区分，避免两条序列同步推进。
    void Seed(u64 seed, u64 sequence = 0) noexcept {
        m_Inc = (sequence << 1u) | 1u; // 必须是奇数，否则序列退化成有限环
        m_State = 0u;
        (void)NextU32();               // 先用一次把状态搅开（PCG 的标准播种流程）
        m_State += seed;
        (void)NextU32();               // 同上：丢掉输出，只为推进状态
    }

    [[nodiscard]] u32 NextU32() noexcept {
        const u64 old = m_State;
        m_State = old * 6364136223846793005ull + m_Inc;

        // 输出函数：先异或高位再旋转。旋转量取原状态的高 5 位，
        // 这一步是 PCG 与裸 LCG 的关键差别——裸 LCG 的低位周期极短，
        // 直接拿来 % bound 会出现"偶数/奇数交替"这类肉眼可见的规律。
        const u32 xorshifted = static_cast<u32>(((old >> 18u) ^ old) >> 27u);
        const u32 rot = static_cast<u32>(old >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((~rot + 1u) & 31u));
    }

    // 64 位取数：高 32 位先出。两半来自同一条序列的连续两步，分布是独立的。
    [[nodiscard]] u64 NextU64() noexcept {
        const u64 high = NextU32();
        return (high << 32u) | NextU32();
    }

    // [0, bound) 的均匀整数。bound == 0 时返回 0（退化输入不崩）。
    //
    // **不能直接 `NextU32() % bound`**：2^32 一般不是 bound 的整数倍，
    // 余数落在前 (2^32 mod bound) 个值上的概率会高一点点。bound 小的时候
    // 偏差可以忽略，但 bound 大（比如 200 万）时偏差能达到千分之几，
    // 而且这种偏差是"系统性的"，掉落表会稳定地偏向几个 id——很难从现象查到根因。
    // 这里用标准拒绝采样：落在"多出来的那截"就重抽。
    [[nodiscard]] u32 Below(u32 bound) noexcept {
        if (bound == 0u) {
            return 0u;
        }
        const u32 threshold = (0u - bound) % bound; // = 2^32 % bound
        for (;;) {
            const u32 value = NextU32();
            if (value >= threshold) {
                return value % bound;
            }
        }
    }

    // [lo, hi] 闭区间的整数。区间跨度必须小于 2^32（调用方保证，游戏里不会超）。
    [[nodiscard]] i32 UniformInt(i32 lo, i32 hi) noexcept {
        if (hi <= lo) {
            return lo; // 空区间：返回下界，别让调用方拿到越界值
        }
        const u32 span = static_cast<u32>(hi - lo) + 1u; // 含两端，所以要 +1
        return lo + static_cast<i32>(Below(span));
    }

    // [0, 1) 的浮点。取 u32 的高 24 位再除以 2^24：
    // 24 位是 float 的尾数精度，除法是精确的 2 的幂，所以结果严格小于 1
    // （直接 cast 整个 u32 再除 2^32 会在某些编译器上凑出 1.0f，导致 Chance(1.0) 依赖实现）。
    [[nodiscard]] f32 NextFloat() noexcept {
        return static_cast<f32>(NextU32() >> 8u) * (1.0f / 16777216.0f);
    }

    [[nodiscard]] f32 UniformFloat(f32 lo, f32 hi) noexcept {
        if (!(hi > lo)) {
            return lo;
        }
        return lo + (hi - lo) * NextFloat();
    }

    // 概率判定。p <= 0 恒 false、p >= 1 恒 true——比让调用方自己算
    // `NextFloat() < p` 更不容易写错边界（0.0 和 1.0 都是常见的配置值）。
    [[nodiscard]] bool Chance(f32 probability) noexcept {
        if (!(probability > 0.0f)) {
            return false;
        }
        if (probability >= 1.0f) {
            return true;
        }
        return NextFloat() < probability;
    }

    // ---- 存档用 ----
    [[nodiscard]] u64 State() const noexcept { return m_State; }
    [[nodiscard]] u64 Increment() const noexcept { return m_Inc; }

    // 恢复时必须原样写回 State/Increment。inc 强制为奇数：
    // 存档被手改坏成偶数时，宁可退化成另一条合法序列，也不要进入周期 1 的死循环。
    void Restore(u64 state, u64 increment) noexcept {
        m_State = state;
        m_Inc = increment | 1u;
    }

private:
    u64 m_State = 0u;
    u64 m_Inc = 1u;
};

} // namespace eva
